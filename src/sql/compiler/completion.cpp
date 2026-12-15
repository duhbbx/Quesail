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
#include "sqlserver_type_methods.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_dynamic.hpp"
#include "conversion_internal.hpp"
#include "index_hints.hpp"
#include "query_name_rules.hpp"
#include "quesail/sql/compiler/conversion.hpp"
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
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <unordered_map>
namespace quesail::sql::compiler {
namespace {
const std::string marker = "__nvd_completion__";
bool mysql(Dialect d) {
  return isMySqlDialect(d);
}
bool wordByte(unsigned char c) {
  return c >= 128 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '#';
}
std::string fold(std::string s) {
  for (auto &c : s)
    if (c >= 'a' && c <= 'z')
      c -= 32;
  return s;
}
bool fuzzyIdentifier(CompletionKind kind) {
  return kind != CompletionKind::Keyword && kind != CompletionKind::Snippet &&
         kind != CompletionKind::Type;
}
int fuzzyPenalty(std::string_view original, std::string candidate, std::string needle) {
  candidate.erase(std::remove(candidate.begin(), candidate.end(), '_'), candidate.end());
  needle.erase(std::remove(needle.begin(), needle.end(), '_'), needle.end());
  if (needle.empty() || needle.size() > candidate.size())
    return -1;
  if (candidate.rfind(needle, 0) == 0)
    return 25;
  const auto initials = matchIdentifierInitials(original, needle);
  if (initials != InitialsMatch::None)
    return initials == InitialsMatch::Whole ? 30 : 33;
  if (candidate.find(needle) != std::string::npos)
    return 40;
  std::size_t offset = 0;
  for (std::size_t begin = 0; begin < needle.size();) {
    auto end = begin + 1;
    while (end < needle.size() && (static_cast<unsigned char>(needle[end]) & 0xc0) == 0x80)
      ++end;
    const auto character = std::string_view(needle).substr(begin, end - begin);
    offset = candidate.find(character, offset);
    if (offset == std::string::npos)
      return -1;
    offset += character.size();
    begin = end;
  }
  return 60;
}
std::optional<int> nameMatch(std::string_view label,const std::string &wanted,bool fuzzy) {
  const auto display=fold(std::string(label));
  const auto last=display.find_last_of('.');
  const auto name=std::string_view(display).substr(last==std::string::npos?0:last+1);
  if (name==wanted) return 20;
  if (wanted.empty() || name.rfind(wanted,0)==0 || display.rfind(wanted,0)==0) return 0;
  if (fuzzy) {
    const auto raw = label.substr(label.size() - name.size());
    const auto penalty=fuzzyPenalty(raw,std::string(name),wanted);
    if (penalty>=0) return -penalty;
  }
  return {};
}
// The first bounded catalog scan can fill up entirely with fuzzy matches.
// In the second pass reserve separate quotas for literal prefixes and exact
// names so neither group can displace the other before ranking.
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
bool betterCandidate(const CompletionItem &a, const CompletionItem &b) {
  if (a.priority != b.priority)
    return a.priority > b.priority;
  const auto first = fold(a.label), second = fold(b.label);
  return first != second ? first < second : a.detail < b.detail;
}
// A quoted candidate must lex as an identifier in the current session.
char identifierOpener(Dialect d, const LanguageOptions &language) {
  if (mysql(d)) return '`';
  switch (d) {
  case Dialect::SQLServer:
  case Dialect::Access:
  case Dialect::SqlAnywhere:
    return '[';
  case Dialect::Drill: {
    const auto mode = language.drillQuotingState.effective(language.drillIdentifierQuote);
    return mode == DrillIdentifierQuote::Bracket ? '[' :
           mode == DrillIdentifierQuote::DoubleQuote ? '"' : '`';
  }
  case Dialect::Cubrid:
    return language.cubridAnsiQuotes ? '"' : '`';
  case Dialect::Ydb:
  case Dialect::SparkSql:
  case Dialect::Flink:
  case Dialect::GoogleSql:
  case Dialect::Impala:
  case Dialect::CouchbaseSql:
  case Dialect::IoTDbTree:
    return '`';
  default:
    return '"';
  }
}
bool escapedIdentifier(Dialect d, const LanguageOptions &language) {
  return language.extension == SqlExtension::ClickHouse || d == Dialect::GoogleSql ||
         (d == Dialect::Ydb && !language.ydbAnsiLexer);
}
bool ident(const Token &t) {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}
const char *valueTypeName(ValueType t) {
  switch (t) {
  case ValueType::Integer:
    return "integer";
  case ValueType::Decimal:
    return "decimal";
  case ValueType::String:
    return "string";
  case ValueType::Boolean:
    return "boolean";
  case ValueType::Null:
    return "null";
  case ValueType::Binary:
    return "binary";
  default:
    return "type unknown";
  }
}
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
  std::string source, code, prefix, missingBodyDelimiter, bodyDelimiter;
  std::size_t cursor, base = 0;
  const CatalogSnapshot *catalog;
  NameResolutionContext names;
  std::string oracleSessionOwner;
  CompletionOptions options;
  CompletionResult result;
  bool allowEmbeddedSql, recoverLiteral;
  bool caseSensitiveRelations = false;
  std::string bindingPrefix;
  std::vector<SqlServerDynamicParameter> embeddedSqlParameters;
  std::vector<Token> tokens, before;
  std::vector<std::size_t> clientSeparators;
  std::vector<std::string> qualifier;
  std::vector<VisibleRelation> visible;
  std::vector<std::string> ctes;
  std::vector<std::string> clickHouseAliases;
  std::unique_ptr<Compilation> parsed;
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
  std::shared_ptr<const StructuredSqlType> dorisStructCompletion;
  bool dorisKeyArgument = false;
  std::shared_ptr<const StructuredSqlType> clickHouseTupleCompletion;
  bool clickHouseTupleArgument = false;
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
  bool oracleReturningProjection = false;
  bool expressionSlot = false;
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
    CatalogObject, ObjectDeclaration, InspectionKeyword, FixedKeywords, VariableTarget, SelectContinuation, CursorName,
    CursorUpdateColumn,
    JoinedUpdateColumn,
    ScalarVariable
  };
  Expect expect = Expect::Expression;
  enum class AliasClause { None, OrderBy, GroupBy, Having, Qualify };
  AliasClause aliasClause = AliasClause::None;
  std::vector<std::string> inspectionWords, keywordChoices;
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
  const char *columnListDetail="column of the indexed table";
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
    return mysql(dialect) || dialect == Dialect::SQLServer || detail::foldQueryNames(dialect, options.language.extension)
        ? fold(n) : n;
  }
  // MySQL-family column names fold independently of table and alias names.
  // Match the binder's catalog policy when comparing qualifiers and scopes.
  std::string relationKey(const std::string &name) const {
    return caseSensitiveRelations ? name : key(name);
  }
  std::string quote(const std::string &name, bool preserveOpener = false) const {
    auto open = identifierOpener(dialect, options.language);
    if (preserveOpener && quotedPrefix && result.replacement.begin < source.size()) {
      if (options.language.extension == SqlExtension::ClickHouse &&
          source.compare(result.replacement.begin, 3, "\xe2\x80\x9c") == 0 &&
          name.find("\xe2\x80\x9d") == std::string::npos)
        return "\xe2\x80\x9c" + name + "\xe2\x80\x9d";
      const auto typed = source[result.replacement.begin];
      // SQLite/H2 brackets cannot encode ']', and H2 folds backtick names.
      if ((typed == '"' || typed == '[' || typed == '`') &&
          !(typed == '[' && (dialect == Dialect::SQLite || dialect == Dialect::H2) &&
            name.find(']') != std::string::npos) &&
          !(typed == '`' && dialect == Dialect::H2 && fold(name) != name))
        open = typed;
    }
    const auto close = open == '[' ? ']' : open;
    const bool escapes = escapedIdentifier(dialect, options.language);
    std::string out(1, open);
    for (const auto ch : name) {
      if (escapes && (ch == close || ch == '\\')) out += '\\';
      else if (ch == close || (ch == '\'' && options.language.extension == SqlExtension::SapIq)) out += ch;
      out += ch;
    }
    return out + close;
  }
  std::string spelling(const std::string &n, bool force = false) const {
    static const std::set<std::string> reserved = {
        "SELECT",   "FROM",       "WHERE",   "ORDER",   "GROUP",  "BY",
        "TABLE",    "VIEW",       "INDEX",   "CREATE",  "DROP",   "ALTER",
        "FUNCTION", "PROCEDURE",  "TRIGGER", "USER",    "ROLE",   "KEY",
        "PRIMARY",  "REFERENCES", "CHECK",   "DEFAULT", "NULL",   "AS",
        "JOIN",     "LEFT",       "RIGHT",   "INNER",   "OUTER",  "CROSS",
        "VALUES",   "SET",        "INSERT",  "UPDATE",  "DELETE", "BEGIN",
        "END",      "WHEN",       "CASE",    "THEN",    "ELSE",   "LIMIT",
        "OFFSET",   "TOP",        "WITH",    "UNION",   "ALL",    "IN",
        "ON",       "AND",        "OR",      "NOT",     "RETURN", "RETURNING",
        "OUTPUT"};
    if (force || n.empty()) return quote(n, force);
    // A leading dollar can start a parameter or a dollar-quoted body.
    // A hash may open a MySQL comment. Preserve SQL Server temp tables.
    std::size_t start = 0;
    if (dialect == Dialect::SQLServer && n.front() == '#')
      start = n.size() > 1 && n[1] == '#' ? 2 : 1;
    const bool dameng = options.language.extension == SqlExtension::Dameng;
    bool simple = start < n.size() && (dameng || n.front() != '$') && !(n.front() >= '0' && n.front() <= '9') &&
                  !(dialect == Dialect::Oracle && !dameng && n.front() == '_');
    for (auto i = start; i < n.size(); ++i)
      if (!wordByte(n[i]) || (!dameng && n[i] == '#') ||
          (dialect == Dialect::Cubrid && n[i] == '$') ||
          ((options.language.extension == SqlExtension::ClickHouse ||
            options.language.extension == SqlExtension::Yellowbrick ||
            dialect == Dialect::Ydb || dialect == Dialect::CouchbaseSql || dialect == Dialect::KsqlDb) &&
           (static_cast<unsigned char>(n[i]) >= 128 || n[i] == '$')))
        simple = false;
    const auto upper = fold(n);
    const bool nativeReserved = needsIdentifierDelimiter(dialect, upper) ||
        (options.language.extension == SqlExtension::ClickHouse &&
         (upper == "SETTINGS" || upper == "FORMAT" || upper == "PREWHERE" ||
          upper == "FINAL" || upper == "SAMPLE" || upper == "GLOBAL" || upper == "QUALIFY")) ||
        (dialect == Dialect::SQLServer && sqlServerReservedWord(upper)) ||
        (dialect == Dialect::TiDB && (upper == "SSL" || upper == "REQUIRE"));
    return !simple || nativeReserved || reserved.count(upper) ||
                   canonicalIdentifier(dialect, n, false) != n
               ? quote(n)
               : n;
  }
  void add(std::string label, std::string insert, std::string detail,
           CompletionKind kind, int priority,
           std::size_t caret = std::string::npos, std::size_t selection = 0,
           SourceRange replacement = {std::size_t(-1), std::size_t(-1)},
           std::string_view filterText = {}, std::string_view comment = {}) {
    stop();
    auto wanted = fold(prefix);
    if (parameterPrefix && !wanted.empty() && wanted[0] == '@')
      wanted.erase(0, 1);
    auto candidate = filterText.empty() ? std::string_view(label) : filterText;
    if (dialect == Dialect::SQLServer && parameterPrefix && !candidate.empty() && candidate.front() == '@')
      candidate.remove_prefix(1);
    const auto match = nameMatch(candidate, wanted, fuzzyIdentifier(kind) && !parameterPrefix);
    if (!match) return;
    priority+=*match;
    const bool relation = kind == CompletionKind::Table || kind == CompletionKind::View ||
                          kind == CompletionKind::MaterializedView || kind == CompletionKind::Alias;
    if (dialect == Dialect::SQLServer && (kind == CompletionKind::Database || kind == CompletionKind::Schema) &&
        !prefix.empty() && candidate.substr(0, prefix.size()) == prefix)
      ++priority;
    if (caseSensitiveRelations && relation && !prefix.empty() && candidate.substr(0, prefix.size()) == prefix)
      ++priority;
    if (!bindingPrefix.empty() && (relation || kind == CompletionKind::Column || kind == CompletionKind::Schema)) {
      const auto name = candidate.substr(candidate.rfind('.') + 1);
      if (name.substr(0, bindingPrefix.size()) == bindingPrefix ||
          candidate.substr(0, bindingPrefix.size()) == bindingPrefix) ++priority;
    }
    if (!dedup
             .insert(std::to_string(int(kind)) + ":" + insert +
                     ((kind == CompletionKind::Function ||
                       kind == CompletionKind::Procedure || kind==CompletionKind::Index || kind==CompletionKind::Trigger)
                          ? ":" + detail
                          : ""))
             .second)
      return;
    if (result.items.size() >= options.maxItems * 8 + 64) {
      // A long list of earlier fuzzy matches must not crowd out a later
      // exact match. Keep the best candidates without growing the buffer.
      std::stable_sort(result.items.begin(), result.items.end(), betterCandidate);
      result.items.resize(options.maxItems);
      result.truncated = true;
    }
    if (replacement.begin == std::size_t(-1))
      replacement = result.replacement;
    if (caret == std::string::npos)
      caret = insert.size();
    // Only pad the original star span. A tight SELECT*FROM must keep both
    // neighbouring keywords intact for every candidate, including snippets.
    const bool star = projectionStar && replacement.begin == result.replacement.begin &&
                      replacement.end == result.replacement.end;
    if (star && starSpaceBefore && !insert.empty() && insert.front() != ' ') {
      insert.insert(insert.begin(), ' ');
      ++caret;
    }
    if (((followingClause && replacement.end == cursor) || (star && starSpaceAfter)) &&
        !insert.empty() && insert.back() != ' ')
      insert += ' ';
    result.items.push_back({std::move(label), std::move(insert),
                            std::move(detail), kind, replacement, caret,
                            selection, priority, std::string(comment)});
  }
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
  std::optional<std::size_t> triggerKeyword(const std::vector<Token> &list,std::size_t start) const {
    if ((dialect!=Dialect::SQLite && (!mysql(dialect) || dialect==Dialect::TiDB)) ||
        !wordAt(list,start,"CREATE")) return {};
    auto i=start+1;
    if (dialect==Dialect::SQLite && (wordAt(list,i,"TEMP") || wordAt(list,i,"TEMPORARY"))) ++i;
    if (dialect==Dialect::MariaDB && wordAt(list,i,"OR") && wordAt(list,i+1,"REPLACE")) i+=2;
    if (mysql(dialect) && wordAt(list,i,"DEFINER")) {
      // The ordinary parser validates the account specification. Here we
      // only locate the trigger introducer inside its bounded header.
      for (++i;i<list.size() && i-start<=12 && !isSymbol(list[i],";");++i)
        if (wordAt(list,i,"TRIGGER")) return i;
      return {};
    }
    if (wordAt(list,i,"TRIGGER")) return i;
    return {};
  }
  std::size_t triggerTerminator(const std::vector<Token> &list,std::size_t at) {
    std::size_t blocks=0,cases=0;
    for (;at<list.size();++at) {
      if ((at&63u)==0) stop();
      const auto &token=list[at];
      if (token.kind==TokenKind::End || (isSymbol(token,";") && !blocks)) break;
      if (wordAt(list,at,"BEGIN")) ++blocks;
      else if (wordAt(list,at,"CASE")) ++cases;
      else if (wordAt(list,at,"END")) {
        if (wordAt(list,at+1,"CASE")) {
          if (cases) --cases;
          ++at;
        } else if (wordAt(list,at+1,"IF") || wordAt(list,at+1,"LOOP") ||
                   wordAt(list,at+1,"WHILE") || wordAt(list,at+1,"REPEAT")) {
          ++at;
        } else if (cases) --cases;
        else if (blocks) --blocks;
      }
    }
    return at;
  }
  bool plainPreludeRead(const std::vector<Token> &list, std::size_t begin, std::size_t end) {
    if (!wordAt(list, begin, "SELECT")) return false;
    for (auto i = begin + 1; i < end; ++i) {
      if ((i & 63u) == 0) stop();
      const auto &token = list[i];
      // Calls, nested statements, assignments and dialect-specific clauses
      // still go through the script observer and its ordinary work budget.
      if (token.kind == TokenKind::Variable || token.kind == TokenKind::Parameter || isSymbol(token, "(") ||
          isSymbol(token, ":=") || isSymbol(token, ":")) return false;
      if (token.kind != TokenKind::Word) continue;
      const auto word = fold(token.value);
      if (word == "INTO" || word == "FOR" || word == "LOCK" || word == "WITH" ||
          word == "SET" || word == "USE" || word == "CALL" || word == "EXEC" ||
          word == "EXECUTE" || word == "BEGIN" || word == "DECLARE" ||
          word == "CREATE" || word == "DROP" || word == "ALTER" || word == "TRUNCATE" ||
          word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE" ||
          (word == "AS" && wordAt(list, i + 1, "OF"))) return false;
    }
    return true;
  }
  std::size_t sqlServerImplicitPrelude(const std::string &normalized, const std::vector<Token> &tokens,
                                      std::size_t first, LanguageOptions language) {
    // Only the statement at the cursor can need recovery. Let the SQL Server
    // parser separate its prefix so an INSERT source or a subquery stays intact.
    const auto begin = tokens[first].range.begin;
    std::size_t depth = 0;
    bool candidate = false;
    for (auto i = first + 1; i < tokens.size() && tokens[i].range.end <= cursor; ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(tokens[i], "(")) ++depth;
      else if (isSymbol(tokens[i], ")") && depth) --depth;
      else if (!depth && sqlServerImplicitStatementStart(tokens[i])) {
        candidate = true;
        break;
      }
    }
    if (!candidate) return begin;
    language.limits.statements = std::min<std::size_t>(language.limits.statements, 256);
    Compilation prefix(dialect, normalized.substr(begin, cursor - begin), std::move(language), "<completion prefix>");
    lex(prefix);
    if (!prefix.diagnostics.empty()) return begin;
    createParser(prefix)->parse();
    auto next = tokens.begin() + first + 1;
    auto boundary = begin;
    for (const auto &statement : prefix.statements) {
      const auto parsedEnd = begin + statement.range.end;
      next = std::lower_bound(next, tokens.end(), parsedEnd, [](const Token &token, std::size_t at) {
        return token.range.begin < at;
      });
      if (next == tokens.end() || next->range.end > cursor || !sqlServerImplicitStatementStart(*next)) break;
      boundary = next->range.begin;
    }
    return boundary;
  }
  // A 64-character variable name, even with multibyte or doubled
  // characters, fits in this bounded prefix probe.
  static constexpr std::size_t maxVariablePrefix = 512;
  // The generic editor treats non-ASCII bytes and # as word characters.
  // In ClickHouse a pasted space, typographic quote or hash comment must
  // survive accepting a candidate, even during incomplete-token recovery.
  bool replacementWordByte(std::size_t pos) const {
    if (pos >= source.size()) return false;
    const auto c = static_cast<unsigned char>(source[pos]);
    if (!wordByte(c)) return false;
    if (options.language.extension != SqlExtension::ClickHouse) return true;
    if (c < 128) return c != '#';
    for (int n = 0; n < 3 && pos && (static_cast<unsigned char>(source[pos]) & 0xc0) == 0x80; ++n)
      --pos;
    const auto tail = std::string_view(source).substr(pos);
    if (::quesail::sql::detail::clickHouseSpaceWidth(tail)) return false;
    if (tail.size() < 3 || tail.substr(0, 2) != "\xe2\x80") return true;
    return tail[2] != '\x98' && tail[2] != '\x99' && tail[2] != '\x9c' && tail[2] != '\x9d';
  }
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
  void scriptPrelude() {
    // Keep byte coordinates unchanged: hide complete neighbouring statements
    // in this private analysis copy, and retain their declarations in an
    // operation-local catalog. Nothing here edits or executes the editor SQL.
    std::vector<Diagnostic> errors;
    std::vector<std::size_t> separators;
    std::optional<std::size_t> unfinished;
    auto normalized = normalizeConversionScript(dialect, source, options.language,
                                                 errors, &separators, nullptr, &unfinished);
    SourceRange repair;
    if (!errors.empty()) {
      // Recover only the unfinished token under the caret. Otherwise the
      // lexer error discards GO / DELIMITER and earlier declarations.
      if (errors.size() != 1) return;
      const auto &error = errors.front();
      if (error.range.begin >= source.size() || error.range.end > source.size()) return;
      const bool identifier = unfinished && *unfinished == error.range.begin;
      auto probe = source;
      const auto opening = source[error.range.begin];
      if (const auto variable = unfinishedUserVariable(error)) {
        // Stub only the variable name to preserve previous declarations.
        repair = {variable->begin + 1, variable->end};
      } else if (identifier && *unfinished < cursor) {
        // Preserve the earlier statements and the current SQL tail. Hide the
        // whole typed prefix, including escapes and spaces, so it cannot turn
        // into SQL, a comment, or a client directive in the prelude copy.
        if (!recoverableIdentifier(*unfinished, error.range.end)) return;
        repair = {*unfinished, cursor};
      } else if ((identifier || (mysql(dialect) && error.message == "unterminated quoted token")) &&
                 error.range.end == source.size() && (opening == '`' || opening == '"' || opening == '\'')) {
        auto opener = error.range.begin;
        if (opener >= cursor) {
          // The lexer may have paired the missing close with the next
          // identifier's opener (e.g. SELECT u.`na| FROM `users` u).
          // Only repair a directly adjacent prefix with a later quoted name.
          auto begin = cursor;
          while (begin && replacementWordByte(begin - 1)) --begin;
          const auto next = source.find(opening, cursor);
          if (!begin || source[begin - 1] != opening || next >= error.range.begin ||
              !replacementWordByte(next + 1)) return;
          opener = begin - 1;
        }
        if (!identifier && (!opener || !quotedUserVariableAt(opener - 1))) return;
        repair = {opener, opener + 1};
      } else if ((dialect == Dialect::SQLServer || dialect == Dialect::SqlAnywhere) &&
                 error.message == "unterminated quoted token" && opening == '"' &&
                 error.range.begin < cursor && error.range.end == source.size()) {
        // An earlier SET may enable quoted identifiers. Keep this token
        // opaque until the active statement is lexed in its own mode.
        probe += '"';
      } else if (dialect == Dialect::SQLServer && error.message == "expected temporary table name" &&
                 opening == '#' && error.range.begin < cursor && cursor <= error.range.end) {
        // Keep all offsets intact, including a caret between two hashes.
        repair = {error.range.end - 1, error.range.end};
      } else return;
      std::fill(probe.begin() + repair.begin, probe.begin() + repair.end, '_');
      errors.clear();
      separators.clear();
      normalized = normalizeConversionScript(dialect, probe, options.language, errors, &separators);
      if (!errors.empty()) return;
    }
    Compilation lexed(dialect, normalized, options.language,
                      "<completion script>");
    lex(lexed, true, true);
    if (!lexed.diagnostics.empty())
      return;
    std::vector<Token> significant;
    for (const auto &t : lexed.tokens)
      if (t.kind != TokenKind::Comment)
        significant.push_back(t);
    // The leading YDB lexer directive may be hidden with a completed
    // statement. Its mode belongs to the entire script.
    if (dialect == Dialect::Ydb) options.language.ydbAnsiLexer = lexed.options.ydbAnsiLexer;
    auto context = std::make_unique<ScriptContext>(dialect, catalog, names);
    auto preludeLanguage = options.language;
    std::size_t keepBegin = 0, keepEnd = normalized.size(), count = 0;
    bool inherited = false;
    const auto chargeStatement = [&] {
      if (++count > std::min<std::size_t>(options.language.limits.statements, 256))
        throw CompilationAborted{};
    };
    auto batch = separators.begin();
    std::size_t scannedBatch = 0;
    for (std::size_t i = 0;
         i < significant.size() && significant[i].kind != TokenKind::End;) {
      stop();
      const auto tokenStart = significant[i].range.begin;
      if (dialect == Dialect::SQLServer)
        while (batch != separators.end() && *batch <= tokenStart && *batch < cursor) {
          context->sqlServerBatchBoundary();
          ++batch;
        }
      if (tokenStart >= cursor)
        break;
      if (isSymbol(significant[i], ";")) {
        keepBegin = significant[i++].range.end;
        continue;
      }
      const auto begin = significant[i].range.begin;
      const bool isRoutine = isRoutineStart({dialect, preludeLanguage.extension}, significant, i,
                                            preludeLanguage.postgresPackages);
      const auto useEnd = dialect == Dialect::SQLServer && begin >= scannedBatch
          ? sqlServerUsePrefixEnd(significant, i, preludeLanguage) : 0;
      if (!useEnd && dialect == Dialect::SQLServer && begin >= scannedBatch) {
        scannedBatch = batch == separators.end() ? normalized.size() : *batch;
        if (!isRoutine && sqlServerControlSyntax(significant, i, scannedBatch, preludeLanguage)) {
          if (cursor <= scannedBatch) {
            keepBegin = begin;
            keepEnd = scannedBatch;
            sqlServerControlBatch = true;
            break;
          }
          chargeStatement();
          // A PRINT-only batch (including IF/ELSE) cannot change the
          // database or table definitions. Keep the preceding USE across
          // GO, but retain the barrier for dynamic SQL and unknown effects.
          bool messagesOnly = false;
          if (preludeLanguage.extension == SqlExtension::None &&
              (wordAt(significant, i, "PRINT") || wordAt(significant, i, "IF") || wordAt(significant, i, "BEGIN"))) {
            const auto prior = parseRoutineForCompletion(dialect, normalized.substr(begin, scannedBatch - begin),
                                                         preludeLanguage, nullptr, true);
            const auto &nodes = prior.ast.nodes;
            messagesOnly = prior.ok() && prior.ast.body && std::all_of(nodes.begin() + 1, nodes.end(),
                [](const auto &node) {
                  return node.kind == ProceduralKind::Block || node.kind == ProceduralKind::If ||
                         node.kind == ProceduralKind::TsqlPrint;
                });
          }
          if (!messagesOnly) context->invalidate();
          inherited = true;
          keepBegin = scannedBatch;
          while (i < significant.size() && significant[i].range.begin < scannedBatch) ++i;
          continue;
        }
      }
      std::size_t end = begin;
      if (isRoutine) {
        chargeStatement();
        const auto length = dialect == Dialect::SQLServer ? scannedBatch - begin : std::string::npos;
        auto previous = parseRoutineForCompletion(dialect, normalized.substr(begin, length), preludeLanguage);
        if (previous.ast.origin.end == 0)
          break;
        end = begin + previous.ast.origin.end;
        // A parsed dollar-quoted body can still take LANGUAGE and other
        // attributes. A partial suffix is not a new statement.
        if (dialect == Dialect::PostgreSQL && !previous.ast.edbSpl &&
            end <= cursor && normalized[end - 1] != ';' &&
            (previous.ast.postgresBody == PostgresRoutineBody::SqlString ||
             previous.ast.postgresBody == PostgresRoutineBody::PlPgSql))
          break;
        if (end > cursor || (end == cursor && normalized[end - 1] != ';')) {
          keepEnd = end;
          break;
        }
        if (previous.ok())
          previous = compileRoutinePrefix(dialect, normalized.substr(begin, length),
                                          preludeLanguage, context.get(), context->namesAtStatement(names));
        if (previous.ok()) {
          if (context->observe(previous))
            break;
        }
      } else {
        const auto trigger=triggerKeyword(significant,i);
        const bool packageDialect = dialect == Dialect::Oracle || preludeLanguage.extension == SqlExtension::EdbAdvancedServer;
        auto next = packageDialect ? statementEndIndex({dialect, preludeLanguage.extension}, significant, i)
                   : trigger ? triggerTerminator(significant, *trigger + 1) : i;
        while (!useEnd && next < significant.size() &&
               significant[next].kind != TokenKind::End &&
               !isSymbol(significant[next], ";"))
          ++next;
        end = useEnd ? useEnd : (next < significant.size() ? significant[next].range.end : normalized.size());
        const bool active = end > cursor || next >= significant.size() || significant[next].kind == TokenKind::End;
        if (active) {
          keepEnd = end;
          if (dialect != Dialect::SQLServer) break;
          end = sqlServerImplicitPrelude(normalized, significant, i, preludeLanguage);
          if (end == begin) break;
        } else if (!useEnd && plainPreludeRead(significant, i, next)) {
          keepBegin = end;
          i = next + 1;
          continue;
        }
        chargeStatement();
        auto previous = compile(dialect, normalized.substr(begin, end - begin),
                                preludeLanguage, context.get(), context->namesAtStatement(names));
        if (dialect == Dialect::SQLServer)
          for (std::size_t root = 1; root < previous->statements.size(); ++root) chargeStatement();
        if (previous->ok()) {
          for (auto root : previous->model.roots) {
            const auto &statement = previous->model.at(root - 1);
            if (dialect == Dialect::TiDB) rememberTiDbHistory(statement);
            if (context->observe(previous->model, root)) {
              context->invalidate();
              break;
            }
          }
          // Reapply deltas to the connection defaults, not to the previous
          // statement's mode. RESET must not retain an earlier override.
          preludeLanguage = options.language;
          context->applyLanguageOptions(preludeLanguage);
        } else {
          // An unrecognized command may change schemas/session state. Do not
          // expose stale catalog suggestions past that uncertainty.
          context->invalidate();
        }
        if (active) {
          inherited = true;
          keepBegin = end;
          break;
        }
      }
      inherited = true;
      keepBegin = end;
      while (i < significant.size() && significant[i].range.begin < end)
        ++i;
    }
    if (dialect == Dialect::SQLServer)
      while (batch != separators.end() && *batch < cursor) {
        context->sqlServerBatchBoundary();
        ++batch;
      }
    if (keepBegin > cursor || keepEnd < cursor)
      return;
    auto mask = [&](std::size_t begin, std::size_t end) {
      for (auto i = begin; i < end; ++i)
        if (normalized[i] != '\n' && normalized[i] != '\r')
          normalized[i] = ' ';
    };
    mask(0, keepBegin);
    mask(keepEnd, normalized.size());
    normalized.resize(source.size());
    if (repair.end > repair.begin)
      normalized.replace(repair.begin, repair.end - repair.begin, source, repair.begin, repair.end - repair.begin);
    clientSeparators = std::move(separators);
    source = std::move(normalized);
    context->applyLanguageOptions(options.language);
    names = context->namesAtStatement(std::move(names));
    if (inherited) {
      declarations = std::move(context);
      catalog = declarations.get();
    }
  }
  void rememberTiDbHistory(const ModelStatement &statement) {
    if (!statement.ddl || (statement.kind != StatementKind::Drop && statement.kind != StatementKind::Truncate))
      return;
    const auto &ddl = *statement.ddl;
    const bool database = ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema;
    if (!database && ddl.object != ObjectKind::Table) return;
    const auto remember = [&](const auto &name) {
      if (!name.empty() && tiDbHistory.size() < 512)
        tiDbHistory.push_back({name, statement.context.database, database,
                               statement.kind == StatementKind::Truncate});
    };
    if (ddl.names.empty()) remember(ddl.name);
    else for (const auto &name : ddl.names) remember(name);
  }

  void tiDbHistoricalNames(TiDbRecoveryAction action) {
    using Action = TiDbRecoveryAction;
    if (parameterPrefix || qualifier.size() > 1) return;
    const bool database = action == Action::FlashbackDatabase;
    for (const auto &item : tiDbHistory) {
      stop();
      if (item.databaseObject != database || (item.truncated && action == Action::RecoverTable)) continue;
      const auto &name = item.name.back();
      const auto &owner = item.name.size() == 2 ? item.name.front() : item.database;
      const auto description = item.truncated ? "earlier TRUNCATE in this script" : "earlier DROP in this script";
      const auto kind = database ? CompletionKind::Database : CompletionKind::Table;
      if (qualifier.empty()) {
        if (database || owner.empty() || fold(owner) == fold(names.database)) {
          add(name, spelling(name, quotedPrefix), description, kind, 150);
        } else if (!quotedPrefix) {
          add(owner + "." + name, spelling(owner) + "." + spelling(name), description, kind, 145);
        }
      } else if (!database && fold(qualifier.front()) == fold(owner)) {
        add(name, spelling(name, quotedPrefix), description, kind, 150);
      }
    }
  }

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
    if (!allowEmbeddedSql || literal.kind != TokenKind::String || dialect != Dialect::Trino ||
        featureStatus(dialect, options.language, SqlFeature::TrinoExecuteImmediate) != FeatureStatus::Available)
      return false;
    const auto position = std::lower_bound(list.begin(), list.end(), literal.range.begin,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    const auto index = std::size_t(position - list.begin());
    return index >= 2 && wordAt(list, index - 2, "EXECUTE") && wordAt(list, index - 1, "IMMEDIATE");
  }
  bool preparedSource(const std::vector<Token> &list, const Token &literal) {
    if (!mysqlPreparedLiterals() || literal.kind != TokenKind::String)
      return false;
    const auto pos = std::lower_bound(list.begin(), list.end(), literal.range.begin,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto index = std::size_t(pos - list.begin());
    if (pos == list.end() || !preparedSourcePrefix(list, index)) return false;
    if (!routineHeader)
      return index == 3 &&
             (list.size() == 4 || (list.size() == 5 && isSymbol(list.back(), ";")));
    RoutineCompletionSite site;
    site.offset = literal.range.begin;
    parseRoutineForCompletion(dialect, source, options.language, &site);
    return site.preparedSqlLiteral;
  }
  bool routineDynamicPrefix(const std::vector<Token> &list, std::size_t at) const {
    if (!allowEmbeddedSql || !routineHeader ||
        !(dialect == Dialect::Oracle || dialect == Dialect::Firebird ||
          (dialect == Dialect::PostgreSQL && base)))
      return false;
    auto preceding = std::lower_bound(list.begin(), list.end(), at,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    const auto previousWord = [&](std::string_view word) {
      while (preceding != list.begin()) {
        --preceding;
        if (preceding->kind != TokenKind::Comment)
          return preceding->kind == TokenKind::Word && fold(preceding->value) == word;
      }
      return false;
    };
    if (dialect == Dialect::Firebird) {
      if (preceding != list.begin() && isSymbol(*(preceding - 1), "(")) --preceding;
      return previousWord("STATEMENT") && previousWord("EXECUTE");
    }
    if (dialect == Dialect::Oracle) {
      const auto saved = preceding;
      if (previousWord("FOR")) return true;
      preceding = saved;
      if (!previousWord("IMMEDIATE")) return false;
    }
    return previousWord("EXECUTE");
  }
  enum class TsqlLiteralContext { None, Execute, SpExecuteSql };
  TsqlLiteralContext sqlServerDynamicPrefix(const std::vector<Token> &list, std::size_t at) const {
    if (!allowEmbeddedSql || dialect != Dialect::SQLServer) return TsqlLiteralContext::None;
    const auto preceding = std::lower_bound(list.begin(), list.end(), at,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    auto index = std::size_t(preceding - list.begin());
    if (index >= 2 && isSymbol(list[index - 1], "(") &&
        (wordAt(list, index - 2, "EXEC") || wordAt(list, index - 2, "EXECUTE")))
      return TsqlLiteralContext::Execute;
    if (index >= 2 && isSymbol(list[index - 1], "=") && list[index - 2].kind == TokenKind::Parameter)
      index -= 2;
    if (index && ident(list[index - 1]) && fold(list[index - 1].value) == "SP_EXECUTESQL")
      return TsqlLiteralContext::SpExecuteSql;
    return TsqlLiteralContext::None;
  }
  void completeSqlServerDynamicSource(const std::vector<Token> &list, const Token &literal) {
    if (literal.kind != TokenKind::String ||
        sqlServerDynamicPrefix(list, literal.range.begin) == TsqlLiteralContext::None) return;
    NameCompletionProbe site{literal.range.begin};
    if (routineHeader) {
      const auto body = compileRoutineForCompletion(dialect, source, options.language, catalog,
                                                    names, literal.range.begin, nullptr, &site, sqlServerControlBatch);
      if (body.ast.function) return;
    } else {
      compileWithNameCompletion(dialect, source, options.language, catalog, names, site);
    }
    if (!site.sqlServerDynamicLiteral) return;
    completeSqlLiteral(literal, &site);
  }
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
  void completeSqlLiteral(const Token &literal, NameCompletionProbe *embeddedScope = nullptr) {
    const auto map = SqlLiteralMap::create(dialect, options.language, source, literal.range,
                                          literal.value.size(), [&] { stop(); });
    if (!map) return;
    const auto decodedCursor = map->decodedOffset(cursor);
    if (!decodedCursor) return;
    auto payloadOptions = options;
    payloadOptions.snippets = false;
    auto payloadNames = names;
    payloadNames.clearLocalSymbols();
    payloadNames.sqlServerTables.reset();
    payloadNames.sqlServerTablesComplete = false;
    payloadNames.sqlServerScalars.reset();
    payloadNames.sqlServerScalarsComplete = false;
    payloadNames.environment = SemanticEnvironment::Sql;
    if (embeddedScope && embeddedScope->sqlServerDynamicDatabase &&
        key(payloadNames.database) != key(*embeddedScope->sqlServerDynamicDatabase)) {
      payloadNames.database = *embeddedScope->sqlServerDynamicDatabase;
      payloadNames.schema.clear();
      payloadNames.routines.clear();
    }
    if (embeddedScope) {
      bindSqlServerDynamicLocals(payloadNames, embeddedScope->sqlServerDynamicParameters, catalog);
      payloadNames.sqlServerScalars.reset();
      for (const auto &parameter : embeddedScope->sqlServerDynamicParameters) {
        stop();
        if (parameter.readOnly) continue;
        auto id = static_cast<std::uint32_t>(payloadNames.locals.size() + 1);
        const auto valueType = parameter.type ? valueCategory(*parameter.type) : ValueType::Unknown;
        payloadNames.locals.push_back({{parameter.name}, id, valueType, parameter.type});
      }
    }
    Completer payloadCompleter(dialect, literal.value, *decodedCursor, catalog, std::move(payloadNames),
                               std::move(payloadOptions), false);
    if (embeddedScope)
      payloadCompleter.embeddedSqlParameters = std::move(embeddedScope->sqlServerDynamicParameters);
    auto nested = payloadCompleter.run();
    auto remap = [&](SourceRange &range) {
      const auto original = map->sourceRange(range);
      if (!original) return false;
      range = *original;
      return true;
    };
    for (auto &diagnostic : nested.diagnostics)
      if (!remap(diagnostic.range)) diagnostic.range = {cursor, cursor};
    if (!remap(nested.replacement)) nested.replacement = {cursor, cursor};
    nested.items.erase(std::remove_if(nested.items.begin(), nested.items.end(),
        [&](CompletionItem &item) {
          stop();
          if (!remap(item.replacement)) return true;
          if (item.cursor > item.insertText.size() ||
              item.selection > item.insertText.size() - item.cursor) return true;
          const auto selectionEnd = item.cursor + item.selection;
          std::string encoded;
          const std::string_view insertion = item.insertText;
          map->appendEncoded(encoded, insertion.substr(0, item.cursor));
          const auto caret = encoded.size();
          map->appendEncoded(encoded, insertion.substr(item.cursor, item.selection));
          item.selection = encoded.size() - caret;
          item.cursor = caret;
          map->appendEncoded(encoded, insertion.substr(selectionEnd));
          if (quoteCollision(map->contents(), item.replacement, encoded, map->closingDelimiter()) ||
              quoteCollision({base, base + code.size()}, item.replacement, encoded, bodyDelimiter))
            return true;
          item.insertText = std::move(encoded);
          return false;
        }), nested.items.end());
    result = std::move(nested);
  }
  bool duckDbNameListAt(const std::vector<Token> &significant, std::size_t offset) const {
    auto i = std::size_t(std::lower_bound(significant.begin(), significant.end(), offset,
        [](const Token &token, std::size_t at) { return token.range.begin < at; }) - significant.begin());
    while (i >= 2 && isSymbol(significant[i - 1], ",") &&
           significant[i - 2].kind == TokenKind::String)
      i -= 2;
    if (i < 3 || !isSymbol(significant[i - 1], "[") || !isSymbol(significant[i - 2], "("))
      return false;
    i -= 2;
    while (i > 1 && isSymbol(significant[i - 1], "(")) --i;
    return wordAt(significant, i - 1, "COLUMNS") &&
        (i < 2 || !isSymbol(significant[i - 2], "."));
  }
  // A comma can also introduce a function argument or sort key. Only
  // commit a tentative star replacement when the marker itself is a
  // complete projection in the parsed query block, not a nested operand.
  bool projectionStart(std::size_t end) const {
    while (end >= 2 && isSymbol(before[end - 1], ".") && ident(before[end - 2])) end -= 2;
    if (!end) return false;
    if (isSymbol(before[end - 1], ",")) return true;
    if ((dialect == Dialect::SQLServer || options.language.extension == SqlExtension::Dameng) &&
        (before[end - 1].kind == TokenKind::Number || isSymbol(before[end - 1], ")") ||
         wordAt(before, end - 1, "PERCENT") || wordAt(before, end - 1, "TIES"))) return true;
    if (wordAt(before, end - 1, "DISTINCT") || wordAt(before, end - 1, "ALL") ||
        (dialect == Dialect::Oracle && wordAt(before, end - 1, "UNIQUE"))) --end;
    return end && wordAt(before, end - 1, "SELECT");
  }
  bool projectionEnd(const Token &token) const {
    return isSymbol(token, ",") || (token.kind == TokenKind::Word && fold(token.value) == "FROM");
  }
  bool projectionMarker() {
    if (!cursorQuery || cursorQuery->kind != StatementKind::Select) return false;
    // The SQL Server probe can lower a qualified marker to a method
    // placeholder. Compare its full source span rather than its spelling.
    const auto offset = routineQueryContext ? 0 : base;
    if (before.size() < qualifier.size() * 2) return false;
    const auto probe = result.replacement.begin + std::size_t(starSpaceBefore);
    const auto begin = qualifier.empty() ? probe :
        before[before.size() - qualifier.size() * 2].range.begin;
    const auto end = probe + marker.size();
    for (const auto &projection : cursorQuery->projections) {
      stop();
      const auto &expr = cursorQuery->expressions.at(projection.expression);
      if (expr.origin.begin + offset == begin && expr.origin.end + offset == end &&
          !projection.sqlServerAssignment) return true;
    }
    return false;
  }
  void recoverProjectionStar() {
    if (result.replacement.begin != cursor || result.replacement.end != cursor || before.empty()) return;
    const bool left = before.back().range.end == cursor && isSymbol(before.back(), "*");
    if (!left && (cursor >= source.size() || source[cursor] != '*')) return;
    const auto count = before.size() - (left ? 1 : 0);
    if (!projectionStart(count)) return;
    auto next = nextCompletionToken();
    if (!left) {
      if (next == tokens.end() || !isSymbol(*next, "*") || next->range.begin != cursor) return;
      do { ++next; } while (next != tokens.end() && next->kind == TokenKind::Comment);
    }
    if (next == tokens.end() || !projectionEnd(*next)) return;
    const SourceRange star = left ? before.back().range : SourceRange{cursor, cursor + 1};
    starSpaceAfter = next->range.begin == star.end && !isSymbol(*next, ",");
    starSpaceBefore = before[count - 1].range.end == star.begin &&
                      !isSymbol(before[count - 1], ".") && !isSymbol(before[count - 1], ",");
    projectionStar = true;
    if (left) before.pop_back();
    result.replacement = star;
  }
  // An unclosed quote hides the rest of the query from the lexer. Recover
  // only lookahead tokens; keep the original left context and byte offsets.
  // This matters for db /*...*/ .schema, calls with an existing argument
  // list, and a FROM already touching the caret.
  void recoverIdentifierLookahead() {
    if (cursor >= base + code.size()) return;
    const auto length = base + code.size() - cursor;
    if (length + 2 > options.language.limits.sourceBytes) return;
    stop();
    const auto cut = std::lower_bound(tokens.begin(), tokens.end(), result.replacement.begin,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto kept = std::size_t(cut - tokens.begin());
    auto language = options.language;
    if (kept + 1 >= language.limits.tokens) return;
    language.limits.tokens -= kept;
    // A dummy left operand lets the regular clause guard inspect the suffix
    // without attributing any of its text to the prefix being completed.
    Compilation tail(dialect, "x " + code.substr(cursor - base), language, "<completion lookahead>");
    lex(tail, true, true);
    if (!tail.diagnostics.empty() || tail.tokens.empty()) return;
    if (detail::protectFollowingClause(tail.tokens, 2, 0)) {
      followingClause = true;
      result.replacement.end = cursor;
    }
    tokens.erase(cut, tokens.end());
    for (auto &token : tail.tokens) {
      if (token.range.begin < 2) continue;
      token.range.begin = cursor + (token.range.begin - 2);
      token.range.end = cursor + (token.range.end - 2);
      if (token.range.begin >= result.replacement.end) tokens.push_back(std::move(token));
    }
  }
  bool scan() {
    if (source.size() > options.language.limits.sourceBytes) {
      result.diagnostics.push_back({DiagnosticCode::ResourceLimit,
                                    {},
                                    "completion source limit exceeded"});
      return false;
    }
    if (cursor > source.size() ||
        (cursor < source.size() &&
         (static_cast<unsigned char>(source[cursor]) & 0xc0) == 0x80)) {
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidEncoding,
           {cursor, cursor},
           "completion cursor must be on a UTF-8 boundary"});
      return false;
    }
    scriptPrelude();
    Compilation outer(dialect, source, options.language, "<completion>");
    auto unfinishedIdentifier = lex(outer, true, true);
    std::vector<Token> significant;
    for (const auto &t : outer.tokens)
      if (t.kind != TokenKind::Comment && t.kind != TokenKind::End)
        significant.push_back(t);
    const bool routineBodies = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody);
    routineHeader = routineBodies &&
        (sqlServerControlBatch ||
         isRoutineStart({dialect, options.language.extension}, significant, 0, options.language.postgresPackages));
    const bool damengTrigger = routineHeader && dialect == Dialect::Oracle &&
        (wordAt(significant, 1, "TRIGGER") ||
         ((wordAt(significant, 1, "EDITIONABLE") || wordAt(significant, 1, "NONEDITIONABLE")) &&
          wordAt(significant, 2, "TRIGGER")) ||
         (wordAt(significant, 1, "OR") && wordAt(significant, 2, "REPLACE") &&
          (wordAt(significant, 3, "TRIGGER") ||
           ((wordAt(significant, 3, "EDITIONABLE") || wordAt(significant, 3, "NONEDITIONABLE")) &&
            wordAt(significant, 4, "TRIGGER")))));
    if (mysqlPreparedLiterals() && recoverLiteral &&
        preparedSourcePrefix(significant, significant.size())) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (d.message == "unterminated quoted token" && at < cursor &&
            d.range.end == source.size() &&
            (source[at] == '\'' || (source[at] == '"' && !options.language.mysqlAnsiIdentifiers()))) {
          auto closed = source;
          closed += source[at];
          result = Completer(dialect, std::move(closed), cursor, catalog, names,
                             options, true, false).run();
          return false;
        }
      }
    }
    if (dialect == Dialect::SQLServer && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() || d.message != "unterminated quoted token")
          continue;
        const auto context = sqlServerDynamicPrefix(significant, at);
        if (context == TsqlLiteralContext::None) continue;
        const auto opening = source[at];
        if (opening != '\'' && opening != 'N' && opening != 'n') continue;
        auto closed = source + (context == TsqlLiteralContext::Execute ? "')" : "'");
        result = Completer(dialect, std::move(closed), cursor, catalog, names,
                           options, true, false).run();
        return false;
      }
    }
    if ((dialect == Dialect::Oracle || dialect == Dialect::Firebird) && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() || !routineDynamicPrefix(significant, at))
          continue;
        const bool alternative = d.message == "unterminated alternative string";
        const auto tail = std::string_view(source).substr(at);
        const auto delimiter = quesail::sql::detail::alternativeQuoteOffset(tail, dialect == Dialect::Oracle);
        const bool national = dialect == Dialect::Oracle && tail.size() >= 2 &&
                              (tail[0] == 'n' || tail[0] == 'N') && tail[1] == '\'';
        if (alternative ? !delimiter : (d.message != "unterminated quoted token" || (tail[0] != '\'' && !national)))
          continue;
        auto closed = source;
        if (alternative) closed += quesail::sql::detail::alternativeQuote(tail, delimiter).terminator;
        else closed += '\'';
        result = Completer(dialect, std::move(closed), cursor, catalog, names,
                           options, true, false).run();
        return false;
      }
    }
    if (options.language.extension == SqlExtension::DuckDb)
      for (const auto &diagnostic : outer.diagnostics) {
        const auto at = diagnostic.range.begin;
        if (diagnostic.message == "unterminated quoted token" && at < cursor &&
            source[at] == '\'' && duckDbNameListAt(significant, at)) {
          duckDbColumnLiteral = diagnostic.range;
          break;
        }
      }
    code = source;
    if (dialect == Dialect::PostgreSQL && routineBodies) {
      // An unfinished dollar body is lexically opaque to the outer SQL
      // parser. Recover it only at a routine or DO body boundary, and
      // keep ordinary strings and comments inside the body opaque.
      for (const auto &diagnostic : outer.diagnostics) {
        const auto start = diagnostic.range.begin;
        if (diagnostic.message != "unterminated dollar string" || start >= cursor)
          continue;
        const auto beforeBody = std::lower_bound(significant.begin(), significant.end(), start,
            [](const Token &token, std::size_t at) { return token.range.begin < at; });
        const auto headerEnd = std::size_t(beforeBody - significant.begin());
        auto headerStart = headerEnd;
        while (headerStart && !isSymbol(significant[headerStart - 1], ";")) --headerStart;
        if (!isRoutineStart({dialect, options.language.extension}, significant, headerStart,
                            options.language.postgresPackages)) continue;
        const auto headerSize = headerEnd - headerStart;
        const bool routineBody = headerSize && wordAt(significant, headerEnd - 1, "AS");
        const bool doBlock = wordAt(significant, headerStart, "DO") &&
            (headerSize == 1 || (headerSize == 3 && wordAt(significant, headerStart + 1, "LANGUAGE")));
        if (!routineBody && !doBlock) continue;
        const auto tagEnd = source.find('$', start + 1);
        if (tagEnd == std::string::npos || tagEnd >= cursor)
          continue;
        auto delimiter = source.substr(start, tagEnd - start + 1);
        if (headerStart) {
          if (!recoverLiteral) continue;
          result = Completer(dialect, source + delimiter, cursor, catalog, names,
                             options, true, false).run();
          return false;
        }
        missingBodyDelimiter = std::move(delimiter);
        bodyDelimiter = missingBodyDelimiter;
        base = tagEnd + 1;
        code = source.substr(base);
        break;
      }
    }
    for (const auto &t : outer.tokens)
      if (opaqueAtCursor(t)) {
        if (options.language.extension == SqlExtension::DuckDb && t.kind == TokenKind::String &&
            source[t.range.begin] == '\'' && duckDbNameListAt(significant, t.range.begin)) {
          duckDbColumnLiteral = t.range;
          break;
        }
        if (preparedSource(significant, t) || trinoImmediateSource(significant, t) ||
            (t.kind == TokenKind::String && tiDbAdvisorSource(significant, t.range.begin))) {
          result.suppressed = true;
          completeSqlLiteral(t);
          return false;
        }
        if (dialect == Dialect::PostgreSQL && routineHeader &&
            t.kind == TokenKind::String && source[t.range.begin] == '$') {
          auto tagEnd = source.find('$', t.range.begin + 1);
          if (tagEnd == std::string::npos)
            break;
          bodyDelimiter = source.substr(t.range.begin, tagEnd - t.range.begin + 1);
          base = tagEnd + 1;
          const auto end = t.range.end - bodyDelimiter.size();
          if (cursor < base || cursor > end) {
            result.suppressed = true;
            return false;
          }
          code = source.substr(base, end - base);
          break;
        }
        result.suppressed = true;
        if (dialect == Dialect::Oracle || dialect == Dialect::Firebird)
          completeRoutineDynamicSource(significant, t);
        else if (dialect == Dialect::SQLServer) completeSqlServerDynamicSource(significant, t);
        return false;
      }
    std::unique_ptr<Compilation> embedded;
    if (base) {
      embedded = std::make_unique<Compilation>(dialect, code, options.language, "<completion code>");
      unfinishedIdentifier = lex(*embedded, true, true);
    }
    if (detail::recoverCaretPunctuation(code, (embedded ? *embedded : outer).tokens, cursor - base)) {
      source.replace(base, code.size(), code);
      embedded = std::make_unique<Compilation>(dialect, code, options.language, "<completion punctuation>");
      unfinishedIdentifier = lex(*embedded, true, true);
    }
    auto &lexed = embedded ? *embedded : outer;
    if (dialect == Dialect::Ydb) options.language.ydbAnsiLexer = lexed.options.ydbAnsiLexer;
    tokens = std::move(lexed.tokens);
    if (base)
      for (auto &token : tokens) {
        token.range.begin += base;
        token.range.end += base;
      }
    followingClause = detail::protectFollowingClause(tokens, cursor, options.recentInputBytes);
    if (catalog && dialect == Dialect::PostgreSQL)
      detail::recoverDashedRelation(tokens, source, cursor, followingClause);
    const auto identifierEnd = [&] {
      auto end = cursor;
      while (end < base + code.size() && replacementWordByte(end))
        ++end;
      return end;
    };
    bool afterClosingQuote = false, quotedVariable = false, recoverLookahead = false;
    result.replacement = duckDbColumnLiteral.value_or(SourceRange{cursor, cursor});
    for (const auto &t : tokens) {
      if (t.range.begin > cursor || t.range.end < cursor ||
          (t.range.begin == cursor && t.kind != TokenKind::Identifier))
        continue;
      if (duckDbColumnLiteral && t.range.begin == duckDbColumnLiteral->begin) break;
      if (opaqueAtCursor(t) ||
          (t.kind == TokenKind::Number && t.range.begin < cursor)) {
        result.suppressed = true;
        if (base) completeRoutineDynamicSource(tokens, t);
        return false;
      }
      if (isInterSystemsSql(dialect) && isSymbol(t, "%") && t.range.end == cursor) {
        result.replacement = t.range;
        break;
      }
      if (damengTrigger && isSymbol(t, ":") && t.range.end == cursor) {
        result.replacement = t.range;
        parameterPrefix = true;
        break;
      }
      if (ident(t) || t.kind == TokenKind::Parameter ||
          t.kind == TokenKind::Variable || (mysql(dialect) && options.language.extension != SqlExtension::ClickHouse &&
                                             isSymbol(t, "@"))) {
        result.replacement = t.range;
        quotedPrefix = t.kind == TokenKind::Identifier;
        quotedVariable = t.kind == TokenKind::Variable && quotedUserVariableAt(t.range.begin);
        if (quotedPrefix || quotedVariable) {
          afterClosingQuote = cursor == t.range.end;
          // A missing close may pair with the opening quote of a later
          // identifier. Do not consume the intervening SQL on acceptance.
          if (cursor < t.range.end && t.range.end < base + code.size() &&
              replacementWordByte(t.range.end) &&
              ((unfinishedIdentifier && base + *unfinishedIdentifier >= t.range.end) ||
               (quotedVariable && std::any_of(lexed.diagnostics.begin(), lexed.diagnostics.end(),
                    [&](const auto &error) {
                      return error.message == "unterminated quoted token" &&
                             base + error.range.begin >= t.range.end;
                    })))) {
            result.replacement.end = identifierEnd();
            recoverLookahead = quotedPrefix && cursor > result.replacement.begin;
          }
        }
        parameterPrefix = t.kind == TokenKind::Parameter;
        break;
      }
    }
    // An unfinished identifier quote is intentionally recoverable; strings and
    // comments remain opaque, including their unfinished forms.
    for (const auto &d : lexed.diagnostics) {
      const auto at = base + d.range.begin;
      if (duckDbColumnLiteral && at == duckDbColumnLiteral->begin) continue;
      if (at >= cursor)
        continue;
      const auto ch = source[at];
      if (recoverLiteral && d.message == "unterminated quoted token" && d.range.end == code.size() &&
          (ch == '\'' || (ch == '"' && !options.language.mysqlAnsiIdentifiers())) && tiDbAdvisorSource(significant, at)) {
        auto closed = source;
        closed.insert(base + code.size(), 1, ch);
        result = Completer(dialect, std::move(closed), cursor, catalog, names, options, true, false).run();
        return false;
      }
      if (recoverLiteral && d.message == "unterminated quoted token" &&
          d.range.end == code.size() && routineDynamicPrefix(tokens, at) &&
          (ch == '\'' ||
           ((ch == 'E' || ch == 'e') && at + 1 < source.size() && source[at + 1] == '\''))) {
        auto closed = source;
        closed.insert(base + code.size(), 1, '\'');
        result = Completer(dialect, std::move(closed), cursor, catalog, names,
                           options, true, false).run();
        return false;
      }
      if (const auto variable = unfinishedUserVariable(d, base)) {
        quotedVariable = true;
        result.replacement = *variable;
        if (d.message == "unterminated quoted token") result.replacement.end = identifierEnd();
        break;
      }
      if (unfinishedIdentifier && d.range.begin == *unfinishedIdentifier) {
        // A single missing close is not permission to replace a previous
        // statement or line. A warehouse token may also end at a newline.
        if (!recoverableIdentifier(at, base + d.range.end)) {
          result.suppressed = true;
          return false;
        }
        quotedPrefix = true;
        // An unfinished quote can extend the lexer diagnostic to EOF. Only
        // replace the identifier at the caret, keeping the SQL tail available
        // for scope recovery (including FROM after a projection).
        result.replacement = {at, identifierEnd()};
        recoverLookahead = true;
        break;
      }
      if (dialect == Dialect::PostgreSQL && routineHeader && ch == '$' &&
          at + 1 == cursor && d.message != "unterminated dollar string")
        continue;
      // A bare # or ## is an incomplete T-SQL table name. Recover only the
      // prefix at the caret. A hash in a MySQL comment remains opaque.
      if (dialect == Dialect::SQLServer && ch == '#' && cursor <= base + d.range.end &&
          d.message == "expected temporary table name") {
        result.replacement = {at, base + d.range.end};
        continue;
      }
      if (d.message == "unterminated quoted SQL token" ||
          d.message == "unterminated Couchbase SQL++ quoted token" ||
          ch == '\'' || ch == '"' || ch == '$' || ch == '`' ||
          (at + 1 < source.size() && source[at + 1] == '\'' &&
           (ch == 'q' || ch == 'Q' || ch == 'n' || ch == 'N' || ch == 'e' ||
            ch == 'E')) ||
          source.compare(at, 2, "/*") == 0 ||
          source.compare(at, 2, "--") == 0 || ch == '#') {
        result.suppressed = true;
        return false;
      }
      if (d.code == DiagnosticCode::InvalidEncoding) {
        result.diagnostics.push_back(d);
        return false;
      }
    }
    if (result.replacement.begin == cursor && result.replacement.end == cursor) {
      auto begin = cursor;
      while (begin > base &&
             replacementWordByte(begin - 1))
        --begin;
      const auto end = followingClause ? cursor : identifierEnd();
      if (dialect == Dialect::SQLServer && begin > base && source[begin - 1] == '@') {
        --begin;
        parameterPrefix = true;
      }
      result.replacement = {begin, end};
    }
    if (recoverLookahead) recoverIdentifierLookahead();
    prefix = source.substr(result.replacement.begin,
                           cursor - result.replacement.begin);
    if (quotedVariable && prefix.size() >= 2) {
      // Let the dialect lexer decode doubled delimiters and SQL-mode
      // dependent escapes. The candidate replaces the entire @ token.
      if (!afterClosingQuote) prefix += prefix[1];
      if (prefix.size() == 3 && prefix[1] == prefix[2]) {
        prefix = "@";
      } else {
        if (prefix.size() > maxVariablePrefix) return false;
        Compilation part(dialect, prefix, options.language, "<variable prefix>");
        lex(part, true, true);
        if (!part.diagnostics.empty() || part.tokens.size() != 2 ||
            part.tokens.front().kind != TokenKind::Variable) return false;
        prefix = "@" + mySqlUserVariableName(part.tokens.front().value);
      }
    } else if (quotedPrefix && options.language.extension == SqlExtension::ClickHouse &&
               prefix.compare(0, 3, "\xe2\x80\x9c") == 0) {
      prefix.erase(0, 3);
      if (afterClosingQuote && prefix.size() >= 3) prefix.resize(prefix.size() - 3);
    } else if (quotedPrefix && escapedIdentifier(dialect, options.language) &&
               prefix.find('\\') != std::string::npos) {
      // Match decoded catalog names even when a prefix contains escaped
      // punctuation or Unicode. Never treat an incomplete escape as SQL.
      if (prefix.size() > 64 * 1024) return false;
      if (!afterClosingQuote) prefix += prefix.front();
      Compilation part(dialect, prefix, options.language, "<identifier prefix>");
      lex(part, true, true);
      if (!part.diagnostics.empty() || part.tokens.size() != 2 ||
          part.tokens.front().kind != TokenKind::Identifier) {
        result.suppressed = true;
        return false;
      }
      prefix = part.tokens.front().value;
    } else if ((quotedPrefix || duckDbColumnLiteral) && !prefix.empty()) {
      const char close = prefix[0] == '[' ? ']' : prefix[0];
      prefix.erase(0, 1);
      std::string unescaped;
      for (std::size_t i = 0; i < prefix.size(); ++i) {
        unescaped += prefix[i];
        if ((prefix[i] == close || (quotedPrefix && options.language.extension == SqlExtension::SapIq &&
                                   prefix[i] == '\'')) &&
            i + 1 < prefix.size() && prefix[i + 1] == prefix[i])
          ++i;
      }
      prefix = std::move(unescaped);
      if (afterClosingQuote && !prefix.empty() && prefix.back() == close)
        prefix.pop_back();
    }
    for (const auto &t : tokens)
      if (t.kind != TokenKind::Comment && t.kind != TokenKind::End &&
          t.range.end <= result.replacement.begin)
        before.push_back(t);
    recoverProjectionStar();
    if (!before.empty() && before.back().value == ".") {
      auto i = before.size() - 1;
      if (dialect == Dialect::SQLServer && i >= 2 && isSymbol(before[i - 1], ".") && ident(before[i - 2])) {
        qualifier = {canonical(before[i - 2]), ""};
        return true;
      }
      while (i > 0 && (ident(before[i - 1]) ||
          (dialect == Dialect::Oracle &&
           before[i - 1].kind == TokenKind::Parameter && !before[i - 1].value.empty() &&
           before[i - 1].value.front() == ':'))) {
        qualifier.push_back(canonical(before[i - 1]));
        if (i < 2 || before[i - 2].value != ".")
          break;
        i -= 2;
      }
      std::reverse(qualifier.begin(), qualifier.end());
    }
    return true;
  }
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
    return dialect==Dialect::Oracle || (dialect==Dialect::PostgreSQL && options.language.calciteExtensions);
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
    if ((!unpivotNullOptions() && dialect!=Dialect::SQLServer) || before.size()<6 ||
        parameterPrefix || !qualifier.empty() ||
        (!isSymbol(before.back(),"(") && !isSymbol(before.back(),","))) return 0;
    const auto open=openColumnList();
    if (!open || !*open) return 0;
    if (wordAt(before,*open-1,"IN") && unpivotHasIn(*open-1)) return 2;
    if (!unpivotNullOptions() || wordAt(before,*open-1,"AS")) return 0;
    const auto outer=openingParenthesis(*open);
    return outer && *outer && wordAt(before,*outer-1,"IN") && unpivotHasIn(*outer-1)?3:0;
  }
  PivotSite pivotCompletionSite() {
    const bool literalBuckets=unpivotNullOptions();
    if ((!literalBuckets && dialect!=Dialect::SQLServer) || parameterPrefix || !qualifier.empty()) return PivotSite::None;
    const auto nearest=openColumnList();
    if (!nearest || !*nearest) return PivotSite::None;
    const auto pivotOpen=[&](auto opening) { return opening && wordAt(before,opening-1,"PIVOT"); };
    const auto end=before.size();
    if (dialect==Dialect::PostgreSQL && wordAt(before,*nearest-1,"FOR")) {
      const auto outer=openingParenthesis(*nearest);
      if (outer && pivotOpen(*outer)) {
        auto slot=*nearest+1;
        for (;slot+1<end && ident(before[slot]) && isSymbol(before[slot+1],",");slot+=2) {
          stop();
          ++pivotAxisWidth;
        }
        if (slot==end) return PivotSite::Axis;
      }
    }
    if (*nearest+1==end && *nearest>=3 && pivotOpen(*nearest-2) &&
        before[*nearest-1].kind==TokenKind::Word) return PivotSite::Argument;
    if (!pivotOpen(*nearest)) return PivotSite::None;
    auto at=*nearest+1;
    if (at==end) return PivotSite::Aggregate;
    if (at+1>=end || before[at].kind!=TokenKind::Word || !isSymbol(before[at+1],"(")) return PivotSite::None;
    at+=2;
    for (;at<end && !isSymbol(before[at],")");++at) {
      if ((at&63u)==0) stop();
      if (!ident(before[at]) && !isSymbol(before[at],".") && !isSymbol(before[at],"*")) return PivotSite::None;
    }
    if (at==end) return PivotSite::None;
    ++at;
    if (literalBuckets && at<end && !wordAt(before,at,"FOR")) {
      if (wordAt(before,at,"AS")) ++at;
      if (at==end || !ident(before[at])) return PivotSite::None;
      ++at;
    }
    if (at==end) return PivotSite::For;
    if (!wordAt(before,at++,"FOR")) return PivotSite::None;
    if (at==end) return PivotSite::Axis;
    if (dialect==Dialect::PostgreSQL && unpivotNameList(end)==at)
      return PivotSite::In;
    return at+1==end && ident(before[at])?PivotSite::In:PivotSite::None;
  }
  std::string pivotCompletionSuffix() {
    if (pivotSite!=PivotSite::Argument && pivotSite!=PivotSite::Axis) return {};
    const auto tail=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t at) { return token.range.begin<at; });
    const auto next=std::find_if(tail,tokens.end(),[](const auto &token) { return token.kind!=TokenKind::Comment; });
    if (next!=tokens.end() && next->kind!=TokenKind::End && !isSymbol(*next,";")) return {};
    std::string result=pivotSite==PivotSite::Argument?") FOR nvd_pivot_axis":"";
    if (dialect==Dialect::PostgreSQL) {
      const auto opening=openColumnList();
      if (pivotSite==PivotSite::Axis && opening && *opening && wordAt(before,*opening-1,"FOR"))
        result+=")";
      result+=" IN (";
      if (pivotAxisWidth>1) result+="(";
      for (std::size_t i=0;i<pivotAxisWidth;++i) result+=i?", NULL":"NULL";
      if (pivotAxisWidth>1) result+=")";
      result+=" AS nvd_bucket)) nvd_pivot_result";
    } else {
      result+=unpivotNullOptions()?" IN ('nvd' AS nvd_bucket)) nvd_pivot_result":
                                      " IN ([nvd_bucket])) AS nvd_pivot_result";
    }
    return result;
  }
  bool sqlServerNamedWindowCompletion() const {
    return featureStatus(dialect, options.language, SqlFeature::SqlServerNamedWindows) == FeatureStatus::Available;
  }
  bool namedWindowCompletion() const {
    return dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite || dialect == Dialect::H2 ||
           dialect == Dialect::Firebird || dialect == Dialect::Kylin || (dialect == Dialect::Trino && options.language.extension != SqlExtension::PrestoSql) ||
           mysql(dialect) || sqlServerNamedWindowCompletion();
  }
  bool namedWindowDefinition(std::size_t opening) {
    if (!namedWindowCompletion() || opening<3 ||
        !wordAt(before,opening-1,"AS") || !ident(before[opening-2])) return false;
    auto name=opening-2;
    while (name && !wordAt(before,name-1,"WINDOW")) {
      stop();
      if (name<3 || !isSymbol(before[name-1],",") || !isSymbol(before[name-2],")")) return false;
      const auto preceding=openingParenthesis(name-2);
      if (!preceding || *preceding<3 || !wordAt(before,*preceding-1,"AS") || !ident(before[*preceding-2]))
        return false;
      name=*preceding-2;
    }
    return name && wordAt(before,name-1,"WINDOW");
  }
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
  std::string expressionSuffix() {
    const bool pg=dialect==Dialect::PostgreSQL;
    auto object=1u;
    if (wordAt(before,0,"CREATE"))
      while (wordAt(before,object,"TEMP") || wordAt(before,object,"TEMPORARY") ||
             wordAt(before,object,"UNLOGGED") || wordAt(before,object,"GLOBAL") ||
             wordAt(before,object,"LOCAL")) ++object;
    const bool tableDdl=(wordAt(before,0,"CREATE") || wordAt(before,0,"ALTER")) &&
                        wordAt(before,object,"TABLE");
    const auto dorisCast = [&](std::size_t open) {
      return open && isSymbol(before[open], "(") && (open < 2 || !isSymbol(before[open - 2], ".")) &&
          (wordAt(before, open - 1, "CAST") ||
           (wordAt(before, open - 1, "TRY_CAST") && !detail::dorisBefore4(options.language)));
    };
    const bool dorisAccess = isDorisGrammar(options.language.extension) && !before.empty() &&
        (isSymbol(before.back(), "[") || isSymbol(before.back(), ".") || isSymbol(before.back(), ",") ||
         dorisCast(before.size() - 1));
    if ((!pg && !tableDdl && !windowOpening && dialect != Dialect::Db2 && !dorisAccess) ||
        source.find_first_of("[(",base)>=result.replacement.begin) return {};
    std::vector<std::size_t> openings;
    std::size_t lastAs = 0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (dorisAccess && wordAt(before, i, "AS")) lastAs = i + 1;
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value=="(" || (token.value=="[" && !isInterSystemsSql(dialect))) {
        if (openings.size()>=options.language.limits.nesting) return {};
        openings.push_back(i);
      }
      else if (token.value==")" || token.value=="]") {
        if (openings.empty() || before[openings.back()].value!=(token.value==")"?"(":"[")) return {};
        openings.pop_back();
      }
    }
    std::string suffix;
    if (windowOpening) {
      for (auto i=openings.rbegin();i!=openings.rend();++i) {
        suffix+=before[*i].value=="["?']':')';
        if (*i==*windowOpening) return suffix;
      }
      return {};
    }
    if (dorisAccess && !tableDdl) {
      // Balance only unfinished access expressions in the probe. In
      // particular, a comma in a projection is not a function argument.
      for (auto it = openings.rbegin(); it != openings.rend(); ++it) {
        const auto open = *it;
        if (isSymbol(before[open], "[")) suffix += ']';
        // Supply a target only in the disposable probe so a partially
        // typed receiver inside CAST can still see the following FROM.
        else if (open >= lastAs && dorisCast(open)) suffix += " AS STRING)";
        else if (open && (wordAt(before, open - 1, "ELEMENT_AT") ||
                          wordAt(before, open - 1, "STRUCT_ELEMENT")) &&
                 (open < 2 || !isSymbol(before[open - 2], "."))) suffix += ')';
        else break;
      }
      return suffix;
    }
    if (dialect == Dialect::Db2 && !tableDdl) {
      // Close only the pending navigation/ranking arguments in the analysis
      // copy. An unmatched outer query is not part of the OLAP invocation.
      for (auto it = openings.rbegin(); it != openings.rend(); ++it) {
        const auto open = *it;
        if (!isSymbol(before[open], "(") || !open) break;
        suffix += ')';
        if (before[open - 1].kind != TokenKind::Word ||
            (open >= 2 && isSymbol(before[open - 2], "."))) continue;
        const auto op = builtinOperator(dialect, {fold(before[open - 1].value)}, {false}, 0);
        if (op && op->kind == RoutineKind::Window) return suffix;
      }
      return {};
    }
    if (std::any_of(openings.begin(),openings.end(),[&](auto i) {
          return isSymbol(before[i],"(") &&
              ((tableDdl && i && wordAt(before,i-1,"CHECK")) ||
               (pg && i>=2 && wordAt(before,i-2,"WITHIN") && wordAt(before,i-1,"GROUP")));
        })) {
      for (auto i=openings.rbegin();i!=openings.rend();++i) suffix+=before[*i].value=="["?']':')';
      return suffix;
    }
    if (!pg) return {};
    for (auto it=openings.rbegin();it!=openings.rend();++it) {
      if (before[*it].value=="[") {
        suffix+=']';
        continue;
      }
      if (*it<2 || before[*it-1].kind!=TokenKind::Word || before[*it-2].kind!=TokenKind::Symbol) break;
      const auto quantifier=fold(before[*it-1].value);
      const auto &op=before[*it-2].value;
      if ((quantifier!="ANY" && quantifier!="SOME" && quantifier!="ALL") ||
          (op!="=" && op!="<>" && op!="!=" && op!="<" && op!=">" && op!="<=" && op!=">=")) break;
      suffix+=')';
    }
    return suffix;
  }
  void findCaseFrames() {
    std::size_t depth=0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(") || (isSymbol(token,"[") && !isInterSystemsSql(dialect))) {
        ++depth;
        continue;
      }
      if (isSymbol(token,")") || isSymbol(token,"]")) {
        if (depth) --depth;
        while (!caseFrames.empty() && caseFrames.back().depth>depth) caseFrames.pop_back();
        continue;
      }
      if (isSymbol(token,";")) {
        caseFrames.clear();
        continue;
      }
      auto *active=!caseFrames.empty() && caseFrames.back().depth==depth?&caseFrames.back():nullptr;
      if (wordAt(before,i,"CASE") && i) {
        const auto &previous=before[i-1];
        static const std::set<std::string> operators{
            "(", "[", ",", "=", ":=", "+", "-", "*", "/", "||", ">", "<", ">=", "<=", "<>", "!="};
        static const std::set<std::string> expressionAfter{
            "SELECT","DISTINCT","ALL","WHEN","WHERE","AND","OR","NOT","ON","HAVING","RETURN","RETURNING","DEFAULT"};
        const bool beginsExpression=(previous.kind==TokenKind::Symbol && operators.count(previous.value)) ||
            (previous.kind==TokenKind::Word && expressionAfter.count(fold(previous.value))) ||
            (active && active->anchor==i-1 &&
             (active->phase==CasePhase::Result || active->phase==CasePhase::Fallback));
        if (beginsExpression && caseFrames.size()<options.language.limits.nesting)
          caseFrames.push_back({depth,i});
        continue;
      }
      if (!active) continue;
      if (wordAt(before,i,"END")) {
        caseFrames.pop_back();
      } else if (wordAt(before,i,"WHEN") &&
                 (active->phase==CasePhase::Subject || active->phase==CasePhase::Result)) {
        *active={depth,i,CasePhase::Condition};
      } else if (wordAt(before,i,"THEN") && active->phase==CasePhase::Condition) {
        *active={depth,i,CasePhase::Result};
      } else if (wordAt(before,i,"ELSE") && active->phase==CasePhase::Result) {
        *active={depth,i,CasePhase::Fallback};
      } else if (active->phase==CasePhase::Condition && wordAt(before,i,"BETWEEN")) {
        active->pendingBetween=true;
      } else if (wordAt(before,i,"AND")) {
        active->pendingBetween=false;
      }
    }
    if (caseFrames.empty() || caseFrames.back().depth!=depth) caseFrames.clear();
    else {
      const auto outer=std::find_if(caseFrames.begin(),caseFrames.end(),[&](const auto &item) {
        return item.depth==depth;
      });
      caseFrames.erase(caseFrames.begin(),outer);
    }
  }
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
    if ((dialect != Dialect::PostgreSQL && dialect != Dialect::H2) ||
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
  std::string caseRecoverySuffix() const {
    if (caseFrames.empty()) return {};
    const auto next=nextCompletionToken();
    if (next!=tokens.end() && next->kind!=TokenKind::End && !isSymbol(*next,";") &&
        !isSymbol(*next,")") && !isSymbol(*next,",") &&
        !(next->kind==TokenKind::Word && (fold(next->value)=="FROM" || fold(next->value)=="AS")))
      return {};
    std::string suffix;
    for (auto frame=caseFrames.rbegin();frame!=caseFrames.rend();++frame) {
      if (frame->phase==CasePhase::Subject) suffix+=" WHEN NULL THEN NULL";
      else if (frame->phase==CasePhase::Condition) {
        if (frame->pendingBetween) suffix+=" AND NULL";
        suffix+=" THEN NULL";
      }
      suffix+=" END";
    }
    return suffix;
  }
  bool postgresOpenSubscriptTarget() {
    std::size_t depth=0;
    bool update=false, target=false;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(") || isSymbol(token,"[")) ++depth;
      else if ((isSymbol(token,")") || isSymbol(token,"]")) && depth) --depth;
      else if (!depth) {
        if (wordAt(before,i,"UPDATE")) update=true;
        else if (update && (wordAt(before,i,"SET") || isSymbol(token,","))) target=true;
        else if (isSymbol(token,"=")) target=false;
        else if (isSymbol(token,";") || wordAt(before,i,"FROM") || wordAt(before,i,"RETURNING") ||
                 wordAt(before,i,"WHERE")) update=target=false;
      }
    }
    return update && target;
  }
  std::string_view sqlServerOutputSuffix() {
    if (dialect!=Dialect::SQLServer || before.empty() ||
        (!wordAt(before,0,"WITH") && !wordAt(before,0,"INSERT") && !wordAt(before,0,"MERGE"))) return {};
    bool insert=wordAt(before,0,"INSERT"), merge=wordAt(before,0,"MERGE"), output=false;
    std::size_t depth=0;
    for (std::size_t i=1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) ++depth;
      else if (isSymbol(before[i],")") && depth) --depth;
      else if (!depth) {
        if (!insert && !merge) {
          if (wordAt(before,i,"UPDATE") || wordAt(before,i,"DELETE") || wordAt(before,i,"SELECT")) return {};
          insert=wordAt(before,i,"INSERT");
          merge=wordAt(before,i,"MERGE");
        }
        if ((insert || merge) && wordAt(before,i,"OUTPUT")) output=true;
        if (output && (wordAt(before,i,"VALUES") || wordAt(before,i,"SELECT") ||
                       wordAt(before,i,"DEFAULT") || wordAt(before,i,"EXEC") ||
                       wordAt(before,i,"EXECUTE") || isSymbol(before[i],";"))) return {};
      }
    }
    if (!output || depth) return {};
    const auto next=std::find_if(tokens.begin(),tokens.end(),[&](const auto &token) {
      return token.kind!=TokenKind::Comment && token.range.begin>=result.replacement.end;
    });
    if (next==tokens.end() || next->kind==TokenKind::End) return merge?";":" DEFAULT VALUES";
    if (insert && isSymbol(*next,";")) return " DEFAULT VALUES";
    return {};
  }
  // Preserve both sources of a cross-schema join, even though their
  // implicit short names coincide. Never reinterpret an explicit alias.
  bool distinguishSources(VisibleRelation &previous, VisibleRelation &next) const {
    if (previous.depth != next.depth) return false;
    const auto left = detail::baseTableOwner(dialect, options.language.extension, previous.table);
    const auto right = detail::baseTableOwner(dialect, options.language.extension, next.table);
    if (names.olapCatalogs) {
      const auto first = detail::olapTablePath(previous.table, &names);
      const auto second = detail::olapTablePath(next.table, &names);
      if (!first.catalog.empty() && !second.catalog.empty() && !first.database.empty() &&
          !second.database.empty() && relationKey(std::string(first.catalog)) != relationKey(std::string(second.catalog))) {
        previous.catalogOwner = first.catalog;
        next.catalogOwner = second.catalog;
        previous.owner = first.database;
        next.owner = second.database;
        return true;
      }
      if (!first.database.empty() && !second.database.empty() &&
          relationKey(std::string(first.database)) != relationKey(std::string(second.database))) {
        previous.owner = first.database;
        next.owner = second.database;
        return true;
      }
    }
    if (left.empty() || right.empty() || relationKey(std::string(left)) == relationKey(std::string(right))) return false;
    previous.owner = left;
    next.owner = right;
    return true;
  }
  bool locateDorisStruct(std::size_t probe) {
    if (!isDorisGrammar(options.language.extension) || parameterPrefix || before.empty()) return false;
    const bool dot = isSymbol(before.back(), ".");
    if (!dot && (quotedPrefix || (!isSymbol(before.back(), "[") && !isSymbol(before.back(), ","))))
      return false;
    for (const auto *program : programs) {
      for (const auto &query : program->queries) {
        for (const auto &access : query.expressions) {
          stop();
          if (access.operands.size() != 2 ||
              (access.kind != ExprKind::Subscript && access.kind != ExprKind::Call)) continue;
          const auto &key = query.expressions.at(access.operands.back());
          if (key.origin.begin != probe) continue;
          if (dot) {
            if (access.kind != ExprKind::Subscript || access.value != "." ||
                key.kind != ExprKind::String || key.value != marker) continue;
          } else {
            if (key.kind != ExprKind::Name || key.name.size() != 1 || key.name.front() != marker) continue;
            if (access.kind == ExprKind::Call) {
              if (access.routineResolved) continue;
              const auto op = builtinOperator(program->sourceProfile(query), access.name, access.nameQuoted, 2);
              if (!op || !isDorisGrammar(op->nativeProfile) ||
                  (op->name != "ELEMENT_AT" && op->name != "STRUCT_ELEMENT") ||
                  (op->name == "STRUCT_ELEMENT" && detail::dorisStructElementRemoved(options.language))) continue;
            }
          }
          const auto &base = query.expressions.at(access.operands.front());
          if (!base.sqlType) continue;
          const auto &type = program->types.get(base.sqlType);
          if (type.arrayDimensions || !type.structured || type.structured->kind != StructuredTypeKind::Row)
            continue;
          dorisStructCompletion = type.structured;
          dorisKeyArgument = !dot;
          result.parsedScope = true;
          return true;
        }
      }
    }
    return false;
  }

  void scopes() {
    const auto localBegin = result.replacement.begin - base,
               localEnd = result.replacement.end - base;
    const bool tsqlVariable = dialect == Dialect::SQLServer && parameterPrefix &&
        !prefix.empty() && prefix.front() == '@';
    const auto replacementMarker = tsqlVariable ? "@" + marker : marker;
    const bool usingSlot = joinColumnSlot();
    locateWildcardExclusion();
    locateDorisReplacement();
    locateDuckDbWildcard();
    unpivotInputClosings=unpivotInputDepth();
    pivotSite=pivotCompletionSite();
    windowOpening=activeWindowOpening();
    windowReference=windowReferenceAtCursor();
    findCaseFrames();
    auto replacementToken = replacementMarker;
    if (windowReference==WindowReference::Direct) replacementToken="()";
    if (windowReference==WindowReference::Copy) replacementToken.clear();
    const auto suffix=expressionSuffix();
    if (usingSlot || !suffix.empty()) {
      const bool target=dialect==Dialect::PostgreSQL && !suffix.empty() && suffix.back()==']' &&
                        postgresOpenSubscriptTarget();
      const auto next = std::find_if(tokens.begin(), tokens.end(), [&](const auto &t) {
        return t.kind != TokenKind::Comment && t.range.begin >= result.replacement.end;
      });
      // Complete an open list in the analysis copy, before a separator or comment.
      if (next == tokens.end() || next->kind == TokenKind::End ||
          (next->kind == TokenKind::Symbol && next->value == ";")) {
        if (usingSlot) replacementToken += ")";
        else {
          replacementToken+=suffix;
          if (target) replacementToken+=" = NULL";
        }
      } else if (!usingSlot && isDorisGrammar(options.language.extension) &&
                 suffix == " AS STRING)" && isSymbol(*next, ")")) {
        // The editor may already have inserted the closing parenthesis.
        replacementToken += " AS STRING";
      } else if (!suffix.empty() && !usingSlot && next->kind==TokenKind::Word &&
                 (fold(next->value)=="FROM" || (target && (fold(next->value)=="WHERE" || fold(next->value)=="RETURNING")))) {
        replacementToken+=suffix;
        if (target) replacementToken+=" = NULL";
      }
    }
    if (unpivotInputClosings) {
      const auto tail=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
          [](const Token &token,std::size_t at) { return token.range.begin<at; });
      const auto next=std::find_if(tail,tokens.end(),[](const auto &token) { return token.kind!=TokenKind::Comment; });
      if (next==tokens.end() || next->kind==TokenKind::End || isSymbol(*next,";")) {
        replacementToken.append(unpivotInputClosings,')');
        if (dialect!=Dialect::Oracle) replacementToken+=" AS nvd_unpivot_result";
      }
    }
    replacementToken+=pivotCompletionSuffix();
    replacementToken+=sqlServerOutputSuffix();
    replacementToken+=caseRecoverySuffix();
    replacementToken+=distinctOnRecoverySuffix();
    if (options.language.extension == SqlExtension::StarRocks && !before.empty() &&
        wordAt(before, before.size() - 1, "QUALIFY")) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End ||
          isSymbol(*next, ";") || isSymbol(*next, ")"))
        replacementToken += " = 1";
    }
    if (wildcardExclusionOpening || dorisReplacementOpening) {
      const auto next = std::find_if(tokens.begin(), tokens.end(), [&](const auto &token) {
        return token.range.begin >= result.replacement.end && token.kind != TokenKind::Comment;
      });
      if (next == tokens.end() || next->kind == TokenKind::End ||
          (next->kind == TokenKind::Word && fold(next->value) == "FROM"))
        replacementToken += ")";
    }
    if (options.language.extension == SqlExtension::ClickHouse) {
      const auto opening = openingParenthesis(before.size());
      if (opening && *opening > 0 && wordAt(before, *opening - 1, "INTERPOLATE")) {
        const auto next = nextCompletionToken();
        if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") ||
            (next->kind == TokenKind::Word && (fold(next->value) == "LIMIT" || fold(next->value) == "OFFSET")))
          replacementToken += ")";
      }
    }
    if (duckDbColumnLiteral || (options.language.extension == SqlExtension::DuckDb &&
        duckDbNameListAt(before, result.replacement.begin))) {
      replacementToken = "'" + marker + "'" + replacementToken.substr(marker.size());
    }
    replacementToken += duckDbWildcardRecovery();
    replacementToken.append(rowFunctionArgumentClosings(), ')');
    // The analysis copy and accepted completion use identical separators.
    // Probe offsets refer to the identifier, edit ranges to the original '*'.
    if (starSpaceBefore) replacementToken.insert(replacementToken.begin(), ' ');
    if (followingClause || starSpaceAfter) replacementToken += ' ';
    const auto probeBegin = result.replacement.begin + std::size_t(starSpaceBefore);
    const auto localProbe = probeBegin - base;
    auto patched = source;
    patched.replace(result.replacement.begin,
                    result.replacement.end - result.replacement.begin, replacementToken);
    const char *documentSuffix = "";
    if (dialect == Dialect::MySQL && result.replacement.end == source.size()) {
      std::size_t closed = 0;
      for (std::size_t i = before.size(); i > 1; --i) {
        const auto &token = before[i-1];
        if (token.kind != TokenKind::Symbol) continue;
        if (token.value == ")") {
          ++closed;
        } else if (token.value == "(") {
          if (closed) {
            --closed;
          } else {
            if (before[i-2].kind == TokenKind::Word && fold(before[i-2].value) == "JSON_TABLE")
              documentSuffix = ", '$' COLUMNS (nvd_json_value INT PATH '$')) AS nvd_json_table";
            break;
          }
        } else if (!closed && (token.value == "," || token.value == ";")) {
          break;
        }
      }
    }
    if (routineHeader) {
      patched += documentSuffix;
      // This suffix exists only in the completion copy. Recover declarations
      // from the partial AST even if the body has no END yet.
      if (!missingBodyDelimiter.empty())
        patched += ";" + missingBodyDelimiter;
      routineSite.offset = probeBegin;
      if (dialect != Dialect::SQLServer) {
        if (!before.empty()) {
          const auto &last = before.back();
          // before contains only significant tokens. A comment or line
          // break after END does not change which block is being closed.
          afterRoutineEnd = last.kind == TokenKind::Word && fold(last.value) == "END";
          if (afterRoutineEnd)
            routineSite.offset = last.range.begin;
        }
      }
      NameCompletionProbe probe{probeBegin};
      routine = compileRoutineForCompletion(dialect, std::move(patched), options.language,
                                            catalog, names, probeBegin,
                                            &routineSite, &probe, sqlServerControlBatch);
      applyMySqlRoutineScope(routine.ast, names);
      nameSite = std::move(probe);
      if (nameSite.oracleOutputDestination) {
        routineSite.variableTarget = true;
        routineSite.oracleBulkDestination = *nameSite.oracleOutputDestination;
      }
      for (const auto &n : routine.model.nodes)
        if (!n.code.empty())
          programs.push_back(&n.code);
    }
    if (!routineHeader) {
      auto fragment = code;
      fragment.replace(localBegin, localEnd - localBegin, replacementToken);
      fragment += documentSuffix;
      NameCompletionProbe probe{localProbe};
      parsed = compileWithNameCompletion(dialect, std::move(fragment), options.language, catalog, names, probe);
      if (auto retry = detail::recoverQueryTail(*parsed, probe)) {
        stop();
        NameCompletionProbe retryProbe{localProbe};
        auto recovered = compileWithNameCompletion(dialect, std::move(*retry), options.language,
                                                   catalog, names, retryProbe);
        if (recovered->syntaxValid && !recovered->model.empty()) {
          parsed = std::move(recovered);
          probe = std::move(retryProbe);
        }
      }
      nameSite = std::move(probe);
    }
    if (parsed && !declarations && !parsed->model.empty()) {
      auto context = std::make_unique<ScriptContext>(dialect, catalog, names);
      bool used = false;
      for (auto root : parsed->model.roots) {
        const auto &q = parsed->model.queries.at(root - 1);
        if (q.origin.end > localBegin)
          continue;
        if (q.ddl || q.package || q.transaction || q.role || q.mysqlHandler || q.mysqlSetTargets || q.mysqlLoadData ||
            q.mysqlFileOutput || q.mysqlSelectInto || q.mysqlExpressionWrites || q.oracleSession || q.oracleDatabaseLink ||
            q.sqlServerSet || q.postgresSearchPath || q.postgresRuntimeSetting || q.postgresNotification ||
            q.postgresRepack || q.postgresReindex || q.postgresPublication || q.postgresSubscription || q.postgresWalWait ||
            q.spannerChangeStream ||
            q.db2Schema || q.db2SetPath || q.db2SetIsolation || q.db2SetLockTimeout || q.firebirdSession ||
            q.kind == StatementKind::Call) {
          if (auto error = context->observe(parsed->model, root)) {
            result.diagnostics.push_back(*error);
            break;
          }
          used = true;
        }
      }
      if (used) {
        names = context->namesAtStatement(std::move(names));
        declarations = std::move(context);
        catalog = declarations.get();
      }
    }
    const auto *ordinary = parsed ? &parsed->model : nullptr;
    if (ordinary && !ordinary->empty())
      programs.push_back(ordinary);
    const ModelProgram *program = nullptr;
    const ModelStatement *chosen = nullptr;
    const ModelExpression *compositeInput = nullptr, *trinoField = nullptr;
    bool oracleRecordMember = false;
    if (locateDorisStruct(routineHeader ? probeBegin : localProbe)) return;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    if (options.language.extension == SqlExtension::ClickHouse) {
      for (const auto *p : programs) {
        for (const auto &q : p->queries) {
          for (const auto &access : q.expressions) {
            stop();
            if (!access.clickHouseTupleReceiver) continue;
            bool argument = false;
            if (access.kind == ExprKind::ClickHouseTupleElement && access.operands.size() >= 2) {
              const auto &key = q.expressions.at(access.operands[1]);
              argument = access.value == "tupleElement";
              if (argument) {
                if (key.kind != ExprKind::Name || key.name.size() != 1 || key.name.front() != identifierMarker) continue;
              } else if (key.kind != ExprKind::String || key.value != identifierMarker) continue;
            } else if (!access.clickHouseTupleColumnParts || access.name.empty() ||
                       access.name.back() != identifierMarker) continue;
            const auto &receiver = p->types.get(access.clickHouseTupleReceiver);
            if (!receiver.structured) continue;
            const bool mapPath = access.clickHouseTupleColumnParts &&
                                 receiver.structured->kind == StructuredTypeKind::Map;
            if (!mapPath && receiver.structured->kind != StructuredTypeKind::Row) continue;
            clickHouseTupleCompletion = receiver.structured;
            clickHouseTupleArgument = argument;
            result.parsedScope = true;
            return;
          }
        }
      }
    }
    if (usingSlot) {
      std::size_t matches = 0;
      for (const auto *p : programs)
        for (const auto &q : p->queries)
          for (const auto &join : q.relations) {
            stop();
            const auto count = std::count(join.usingColumns.begin(), join.usingColumns.end(), identifierMarker);
            if (!count) continue;
            matches += count;
            if (matches == 1) {
              usingQuery = &q;
              usingJoin = &join;
            }
          }
      if (matches != 1) {
        usingQuery = nullptr;
        usingJoin = nullptr;
      }
    }
    if (usingJoin) {
      result.parsedScope = true;
      return;
    }
    for (const auto *p : programs)
      for (const auto &q : p->queries)
        for (const auto &e : q.expressions)
          if (((e.kind == ExprKind::Name || e.kind == ExprKind::Db2OrderOf || e.kind == ExprKind::PostgresCompositeField ||
                e.kind == ExprKind::TrinoRowField || e.kind == ExprKind::OracleRecordField) &&
               std::find(e.name.begin(), e.name.end(), identifierMarker) !=
                   e.name.end()) ||
              (e.kind == ExprKind::Parameter && e.value == replacementMarker)) {
            program = p;
            chosen = &q;
            oracleRecordMember = e.kind == ExprKind::OracleRecordField;
            trinoField = e.kind == ExprKind::TrinoRowField || e.trinoRowColumnParts ? &e : nullptr;
            compositeInput = (oracleRecordMember || e.kind == ExprKind::PostgresCompositeField)
                ? &q.expressions.at(e.operands.front()) : nullptr;
            expressionSlot = true;
            if (dialect == Dialect::Oracle) oracleSequenceCursor = std::size_t(&e - q.expressions.data());
            break;
          }
    if (!chosen)
      for (const auto *p : programs)
        for (const auto &q : p->queries) {
          const auto at = p == ordinary ? localProbe : probeBegin;
          const auto inMySqlLock = dialect == Dialect::MySQL && nameSite.kind == NameCompletionKind::LockRelation &&
              std::any_of(q.rowLocks.begin(), q.rowLocks.end(), [&](const auto &lock) {
                return lock.origin.begin <= at && at <= lock.origin.end;
              });
          if (((q.origin.begin <= at && q.origin.end >= at) || inMySqlLock) &&
            (!chosen || q.origin.end - q.origin.begin <
                            chosen->origin.end - chosen->origin.begin)) {
            program = p;
            chosen = &q;
          }
        }
    if (chosen && nameSite.sqlServerCursorUpdateColumns && chosen->sqlServerCursor && chosen->source)
      chosen = &program->at(chosen->source - 1);
    cursorQuery = chosen;
    if (dialect == Dialect::Db2 && chosen && program &&
        (nameSite.db2OrderSite == Db2OrderSite::Key || nameSite.db2OrderSite == Db2OrderSite::Designator) &&
        chosen->kind == StatementKind::Select && !chosen->setOperation && !chosen->valuesQuery) {
      // ORDER OF consumes a correlation name, not columns and not unrelated
      // catalog tables. An alias hides its source even if the CTE is in scope.
      for (const auto &entry : chosen->scope.tables) {
        stop();
        const auto &table = chosen->tables.at(entry.table);
        if (!entry.name.empty() &&
            db2OrderSource(*program, table, options.language.extension, nameSite.db2WindowOrder) ==
                Db2OrderSource::Ordered)
          db2OrderDesignators.push_back(entry.name);
      }
    }
    // CTE bodies and set operands are independent query scopes. A partially
    // typed table is still the completion marker, so set.recursive alone cannot
    // tell us that the cursor is at a legal self-reference site.
    if (chosen && qualifier.empty() && std::any_of(chosen->tables.begin(), chosen->tables.end(),
        [&](const auto &table) { return table.name.size() == 1 && table.name.front() == identifierMarker; })) {
      const bool pg = dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None;
      const auto mayReferenceSelf = [&] {
        if (!pg) return true;
        const auto nullable = detail::nullableJoinInputs(*chosen, [&] { stop(); });
        for (std::size_t i = 0; i < chosen->tables.size(); ++i) {
          const auto &input = chosen->tables[i];
          if (input.name.size() == 1 && input.name.front() == identifierMarker) return !nullable[i];
        }
        return false;
      };
      const auto offerSelf = [&](const std::string &name, QueryId id, bool recursive, bool aliases) {
        if (!id || id > program->queries.size()) return;
        const auto &body = program->queries[id - 1];
        if (!body.setOperation || body.setOperation->right != chosen->id || body.setOperation->recursive ||
            !detail::allowsRecursiveStep(dialect, options.language.extension, recursive, aliases, *body.setOperation))
          return;
        if (!body.ctes.empty() && (!pg || std::any_of(body.ctes.begin(), body.ctes.end(),
              [&](const auto &nested) { return nested.name == name; }))) return;
        if (pg && std::any_of(chosen->ctes.begin(), chosen->ctes.end(),
              [&](const auto &nested) { return nested.name == name; })) return;
        if (mayReferenceSelf()) nameSite.ctes.push_back(name);
      };
      for (const auto &owner : program->queries) {
        stop();
        for (const auto &cte : owner.ctes)
          offerSelf(cte.name, cte.query, owner.recursiveWith, !cte.columns.empty());
        if (pg && owner.ddl && owner.ddl->postgresRecursiveView && !owner.ddl->name.empty())
          offerSelf(owner.ddl->name.back(), owner.source, true, true);
      }
    }
    if (oracleSequenceCursor && chosen && program && chosen->kind == StatementKind::Select) {
      // A scalar subquery or one arm of a set operation is not an
      // independent projection. Mirror the direct INSERT/CTAS sources.
      for (const auto rootId : program->roots) {
        stop();
        const auto &root = program->at(rootId - 1);
        if (rootId == chosen->id || (root.source == chosen->id && detail::oracleSequenceSource(root))) {
          oracleSequenceProjection = true;
          break;
        }
      }
    }
    if (chosen && program && expressionSlot && options.snippets && prefix.empty() && !before.empty() &&
        before.back().kind == TokenKind::Symbol &&
        postgresDistanceOperator(program->sourceProfile(*chosen), before.back().value) != PostgresDistance::None) {
      const bool bits = postgresDistanceOperator(program->sourceProfile(*chosen), before.back().value) ==
                        PostgresDistance::BitVector;
      for (const auto &op : chosen->expressions) {
        stop();
        if (op.kind != ExprKind::Binary || op.value != before.back().value || op.operands.size() != 2) continue;
        const auto &right = chosen->expressions.at(op.operands.back());
        if (right.kind != ExprKind::Name || right.name.size() != 1 || right.name.front() != identifierMarker) continue;
        const auto &left = chosen->expressions.at(op.operands.front());
        auto type = program->types.get(left.sqlType);
        if (left.binding && !type.length && left.binding->scope && left.binding->scope <= program->queries.size()) {
          const auto &binding = *left.binding;
          const auto &tables = program->at(binding.scope - 1).tables;
          if (binding.table < tables.size()) {
            const auto &table = tables[binding.table].definition;
            if (table && binding.column < table->columns.size() && table->columns[binding.column].sqlType)
              type = *table->columns[binding.column].sqlType;
          }
        }
        if (options.language.extension == SqlExtension::CockroachDb && !postgresNativeType(type, "vector"))
          break;
        const auto kind = postgresVectorKind(type);
        if (kind != PostgresVectorKind::None && bits == (kind == PostgresVectorKind::Bit)) {
          distanceKind = kind;
          distanceWidth = type.length;
        }
        break;
      }
    }
    if (trinoField && chosen && program && !trinoField->name.empty() &&
        trinoField->name.back() == identifierMarker) {
      SqlType receiver;
      if (trinoField->kind == ExprKind::TrinoRowField) {
        receiver = program->types.get(chosen->expressions.at(trinoField->operands.front()).sqlType);
      } else {
        const auto *binding = trinoField->binding ? &*trinoField->binding :
            trinoField->coalescedBindings.empty() ? nullptr : &trinoField->coalescedBindings.front();
        if (binding) {
          const auto &table = program->at(binding->scope - 1).tables.at(binding->table).definition;
          if (table) {
            const auto &column = table->columns.at(binding->column);
            if (column.sqlType) receiver = *column.sqlType;
          }
        }
        for (std::size_t i = trinoField->trinoRowColumnParts; i + 1 < trinoField->name.size(); ++i) {
          if (receiver.arrayDimensions || !receiver.structured ||
              receiver.structured->kind != StructuredTypeKind::Row) break;
          const auto &row = *receiver.structured;
          const auto key = asciiUpper(trinoField->name[i]);
          std::optional<std::size_t> field;
          bool ambiguous = false;
          for (std::size_t j = 0; j < row.names.size(); ++j) {
            stop();
            if (asciiUpper(row.names[j]) != key) continue;
            ambiguous = field.has_value();
            field = j;
            if (ambiguous) break;
          }
          if (!field || ambiguous) { receiver = {}; break; }
          auto next = row.fields[*field];
          receiver = std::move(next);
        }
      }
      if (!receiver.arrayDimensions && receiver.structured && receiver.structured->kind == StructuredTypeKind::Row)
        trinoRowCompletion = std::move(receiver.structured);
    }
    if (nameSite.sqlServerMethodReceiver && chosen && program) {
      const auto range = *nameSite.sqlServerMethodReceiver;
      for (const auto &expression : chosen->expressions) {
        if (expression.origin.begin != range.begin || expression.origin.end != range.end) continue;
        sqlServerInstanceMethod = sqlServerMethodOwner(program->types.get(expression.sqlType).opaqueName);
        if (sqlServerInstanceMethod) break;
      }
    } else if (nameSite.sqlServerXmlWriteMethod && chosen && chosen->sqlServerScalarAssignment) {
      const auto &assignment = *chosen->sqlServerScalarAssignment;
      const auto &context = chosen->context;
      const SqlType *type = nullptr;
      if (assignment.localSymbol) {
        const auto local = std::find_if(context.localSymbols().begin(), context.localSymbols().end(), [&](const auto &binding) {
          return binding.symbol == assignment.localSymbol;
        });
        if (local != context.localSymbols().end()) type = local->sqlType.get();
      } else if (const auto index = sqlServerScalarIndex(context, assignment.variable.name)) {
        type = context.sqlServerScalars->at(*index).type.get();
      }
      if (type) sqlServerInstanceMethod = sqlServerMethodOwner(type->opaqueName);
    }
    if (compositeInput) {
      compositeFieldSite = punctuationCompletion = true;
      const auto field = [&](const std::string &name) {
        stop();
        add(name, spelling(name, quotedPrefix), oracleRecordMember ? "PL/SQL record field" : "composite field",
            CompletionKind::Column, 152);
      };
      if (oracleRecordMember) {
        const auto &input = *compositeInput;
        auto shape = input.oracleSubscriptReceiver ? input.oracleSubscriptReceiver->elementRecord
            : findProceduralRecordField(input.localRecord, input.name.begin(), input.name.end()).nested;
        const auto at = program == ordinary ? localProbe : probeBegin;
        const bool bulkSelect = !chosen->oracleBulkSelectInto.empty();
        const auto &targets = bulkSelect ? chosen->oracleBulkSelectInto : chosen->returningInto;
        const bool bulkRoutineDestination = routineSite.variableTarget && routineSite.oracleBulkDestination;
        const bool returningDestination = bulkRoutineDestination || std::any_of(targets.begin(), targets.end(),
            [&](ExprId id) {
              const auto span = chosen->expressions.at(id).origin;
              return span.begin <= at && at < span.end;
            });
        const bool writable = !returningDestination || !input.localSymbol ||
            (input.localSymbol < routine.ast.symbols.size() &&
             routineSymbolWritable({dialect, options.language.extension}, routine.ast.symbols[input.localSymbol]));
        const auto bulkCollection = [](const auto &collection) {
          return collection && (collection->index.family == TypeFamily::Unknown ||
                                collection->index.family == TypeFamily::Integer);
        };
        if (shape) {
          result.truncated |= shape->columns.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; writable && i < std::min(shape->columns.size(), options.maxCatalogEntries); ++i) {
            const auto &column = shape->columns[i];
            if (column.hidden) continue;
            if (returningDestination && (bulkRoutineDestination || bulkSelect || chosen->oracleBulkReturning) &&
                !bulkCollection(column.oracleCollection)) {
              if (!shape->nestedRecords) continue;
              const auto record = shape->nestedRecords->find(column.name);
              if (record == shape->nestedRecords->end() || !record->second ||
                  !std::all_of(record->second->columns.begin(), record->second->columns.end(), [&](const auto &member) {
                    return bulkCollection(member.oracleCollection);
                  }))
                continue;
            }
            field(column.name);
          }
        }
      } else if (compositeInput->kind == ExprKind::Row) {
        const auto count = compositeInput->operands.size();
        result.truncated |= count > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(count, options.maxCatalogEntries); ++i)
          field("f" + std::to_string(i + 1));
      } else if (const auto *shape = postgresCompositeDefinition(*program, *compositeInput, options.language)) {
        result.truncated |= shape->columns.size() > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(shape->columns.size(), options.maxCatalogEntries); ++i)
          if (!shape->columns[i].hidden) field(shape->columns[i].name);
      }
    }
    if (chosen && program == ordinary && ordinary && dialect == Dialect::MySQL &&
        std::any_of(ordinary->roots.begin(), ordinary->roots.end(), [&](auto id) {
          const auto &root = ordinary->at(id - 1);
          return root.mysqlExplain && root.mysqlExplain->schema && root.origin.begin < chosen->origin.begin &&
                 chosen->origin.end <= root.origin.end;
        })) {
      names.database = chosen->context.database;
      names.schema = chosen->context.schema;
    }
    std::map<std::string, std::size_t> shadowed;
    // SQLite can match an outer alias/column pair if the nearer relation
    // lacks the typed field. For a bare dot, keep the nearest list concise.
    bool sqliteLookup = dialect == Dialect::SQLite && qualifier.size() == 1 && !prefix.empty();
    std::size_t sqliteDepth = 0;
    std::size_t ancestors = 0;
    const std::vector<std::size_t> *visibleParent = nullptr;
    if (chosen && program != ordinary)
      routineQueryContext = &chosen->context;
    const auto at = program == ordinary ? localProbe : probeBegin;
    if (chosen && program && options.language.extension == SqlExtension::ClickHouse &&
        expressionSlot && qualifier.empty()) {
      // A CTE body has its own relation scope but can see preceding scalar
      // declarations in its enclosing WITH. Never reach into a sibling.
      for (const auto &query : program->queries) {
        stop();
        if (at < query.origin.begin || at >= query.origin.end) continue;
        for (const auto &item : query.clickHouseScalars) {
          stop();
          if (item.origin.end > at) break;
          if (clickHouseAliases.size() >= options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          clickHouseAliases.push_back(item.name);
        }
      }
    }
    if (dialect == Dialect::Oracle && routineQueryContext)
      oracleCollectionIndexSite = std::any_of(chosen->expressions.begin(), chosen->expressions.end(), [&](const auto &e) {
        if (!e.oracleCollectionSubscript) return false;
        const auto span = chosen->expressions.at(e.operands.back()).origin;
        return span.begin <= at && at < span.end;
      });
    if (dialect==Dialect::Oracle && chosen) findOracleMacroOperand(*chosen, at);
    if (dialect==Dialect::SQLServer && chosen) {
      const auto covers=[&](const auto &projection) {
        const auto &range=chosen->expressions.at(projection.expression).origin;
        return range.begin<=at && at<range.end;
      };
      sqlServerOutput=std::any_of(chosen->returning.begin(),chosen->returning.end(),covers);
      if (!sqlServerOutput && chosen->outputInto) {
        const auto &projections=chosen->outputInto->projections;
        sqlServerOutput=std::any_of(projections.begin(),projections.end(),covers);
      }
    }
    std::vector<std::size_t> joinTables;
    const std::vector<std::size_t> noArgumentTables;
    bool joinScope = false, h2Argument = false;
    for (auto *q = chosen;
         q && ancestors++ < options.language.limits.nesting;) {
      result.parsedScope = true;
      const bool insideReturning = q->postgresReturning && q->postgresReturning->origin.begin <= at &&
                                   at <= q->postgresReturning->origin.end;
      postgresMergeReturning |= insideReturning && q->kind == StatementKind::Merge;
      const bool oracleOutput = dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
          std::any_of(q->returning.begin(), q->returning.end(), [&](const auto &projection) {
            const auto span = q->expressions.at(projection.expression).origin;
            return span.begin <= at && at < span.end;
          });
      oracleReturningProjection |= oracleOutput;
      // Target lists are completed separately. A branch expression (including
      // an enclosing branch of a correlated subquery) sees only existing rows.
      auto mergeMatch = MergeMatch::Matched;
      if (q->kind == StatementKind::Merge && q->targetTable) {
        for (const auto &clause : q->mergeClauses) {
          if (clause.origin.begin <= at && at < clause.origin.end) {
            mergeMatch = clause.match;
            break;
          }
        }
      }
      const bool oracleMergeOutput = oracleOutput && q->kind == StatementKind::Merge && q->targetTable;
      const auto *visibleHere = visibleParent;
      if (q == chosen) {
        for (const auto &table : q->tables) {
          const auto coversArgument = [&](ExprId id) {
            const auto range = q->expressions.at(id).origin;
            return range.begin <= at && at <= range.end;
          };
          if (table.sqliteJsonWalk &&
              std::any_of(table.sqliteJsonWalk->arguments.begin(),
                          table.sqliteJsonWalk->arguments.end(), coversArgument)) {
            rowSourceArgument = true;
            break;
          }
          if (table.snowflakeFlatten && coversArgument(table.snowflakeFlatten->syntax.input)) {
            visibleHere = &table.snowflakeFlatten->argumentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.h2RowFunction &&
              std::any_of(table.h2RowFunction->arguments.begin(),
                          table.h2RowFunction->arguments.end(), coversArgument)) {
            visibleHere = &noArgumentTables;
            rowSourceArgument = h2Argument = true;
            break;
          }
          if (table.trinoUnnest &&
              std::any_of(table.trinoUnnest->syntax.arguments.begin(),
                          table.trinoUnnest->syntax.arguments.end(), coversArgument)) {
            visibleHere = &table.trinoUnnest->argumentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.postgresJsonTable && (coversArgument(table.postgresJsonTable->document) ||
              std::any_of(table.postgresJsonTable->passing.begin(), table.postgresJsonTable->passing.end(),
                          [&](const auto &argument) { return coversArgument(argument.value); }))) {
            visibleHere = &table.postgresJsonTable->argumentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.jsonTable && coversArgument(table.jsonTable->document)) {
            visibleHere = &table.jsonTable->documentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.oracleRowSource) {
            const auto &row = *table.oracleRowSource;
            const auto &input = q->expressions.at(row.syntax.value);
            const bool inside = input.kind == ExprKind::Call
                ? std::any_of(input.operands.begin(), input.operands.end(), coversArgument)
                : coversArgument(row.syntax.value);
            if (inside) {
              visibleHere = &row.argumentTables;
              rowSourceArgument = true;
              break;
            }
          }
          if (table.postgresTableFunction &&
              std::any_of(table.postgresTableFunction->members.begin(),
                          table.postgresTableFunction->members.end(), [&](const auto &member) {
                const auto &actuals = q->expressions.at(member.call).operands;
                return std::any_of(actuals.begin(), actuals.end(), coversArgument);
              })) {
            visibleHere = &table.postgresTableFunction->argumentTables;
            rowSourceArgument = true;
            break;
          }
          if (table.sqlServerFunction &&
              std::any_of(table.sqlServerFunction->arguments.begin(),
                          table.sqlServerFunction->arguments.end(), coversArgument)) {
            visibleHere = &table.sqlServerFunction->argumentTables;
            rowSourceArgument = true;
            break;
          }
        }
      }
      if (q == chosen && !rowSourceArgument) {
        visibleJoinRoot = q->from;
        for (std::size_t i = 0; i < q->relations.size(); ++i) {
          stop();
          const auto condition = q->relations[i].condition;
          if (!condition) continue;
          const auto range = q->expressions.at(condition).origin;
          if (range.begin > at || range.end <= at) continue;
          // Only this join subtree is visible in its ON predicate.
          visibleJoinRoot = RelationId(i + 1);
          joinTables = relationLeaves(*q, visibleJoinRoot, [this] { stop(); });
          visibleHere = &joinTables;
          joinScope = true;
          break;
        }
      }
      for (std::size_t i = 0; i < q->tables.size(); ++i) {
        if ((mergeMatch == MergeMatch::NotMatchedTarget && q->targetTable == i) ||
            (mergeMatch == MergeMatch::NotMatchedSource && q->targetTable != i)) continue;
        if (oracleMergeOutput && i != *q->targetTable) continue;
        if (visibleHere && std::find(visibleHere->begin(), visibleHere->end(), i) == visibleHere->end())
          continue;
        const auto &t = q->tables[i];
        if (t.rowVersion && !insideReturning) continue;
        if (dialect==Dialect::SQLServer) {
          const bool inOutput=q==chosen && sqlServerOutput;
          if ((t.pseudo && (t.alias=="inserted" || t.alias=="deleted") && !inOutput) ||
              (inOutput && q->targetTable==i)) continue;
        }
        bool incomingRow = false;
        if (t.pseudo && !q->conflicts.empty()) {
          bool fromConflict = false, inAction = false;
          for (const auto &arm : q->conflicts) {
            stop();
            if (arm.incomingTable != i) continue;
            fromConflict = true;
            incomingRow = !arm.rowAlias.empty(); // MySQL also exposes unqualified incoming columns.
            inAction |= arm.actionRange.end && arm.actionRange.begin <= at && at <= arm.actionRange.end;
          }
          if (fromConflict && q == chosen && !inAction) continue;
        }
        const auto alias =
            t.alias.empty() ? (t.name.empty() ? std::string{} : t.name.back())
                            : t.alias;
        // Anonymous derived tables contribute their output columns. They
        // neither declare a qualifier nor shadow another anonymous source.
        if (alias.empty() && ((t.query && t.definition) || (q == chosen && q->oracleMultiInsert && t.pseudo))) {
          visible.push_back({{}, t, false, ancestors - 1});
          continue;
        }
        if (alias.empty() || alias == identifierMarker) continue;
        const auto shortName = relationKey(alias);
        const bool sqliteMatch = sqliteLookup && shortName == relationKey(qualifier.front());
        if (qualifier.size() == 2 && shortName == relationKey(qualifier.back())) {
          const auto owner = detail::baseTableOwner(dialect, options.language.extension, t);
          if (!owner.empty() && relationKey(std::string(owner)) != relationKey(qualifier.front())) continue;
        }
        const auto [prior, fresh] = shadowed.emplace(shortName, visible.size());
        VisibleRelation next{alias, t, incomingRow, ancestors - 1};
        if (!fresh && !distinguishSources(visible[prior->second], next)) {
          if (!sqliteMatch || ancestors <= sqliteDepth) continue;
          prior->second = visible.size();
        }
        if (sqliteMatch) {
          sqliteDepth = ancestors;
          if (!t.definition || !t.definition->complete) sqliteLookup = false;
        }
        visible.push_back(std::move(next));
      }
      for (const auto &cte : q->ctes)
        if (cte.query && cte.query <= program->queries.size() &&
            program->queries[cte.query - 1].origin.end < at)
          ctes.push_back(cte.name);
      if (h2Argument || !q->scope.parent || *q->scope.parent == 0 ||
          *q->scope.parent > program->queries.size())
        break;
      visibleParent = q->scope.parentTables ? &*q->scope.parentTables : nullptr;
      q = &program->queries[*q->scope.parent - 1];
    }
    if (chosen && chosen->inspection) return;
    // A token-based partial scope is a fallback for syntactically unfinished
    // queries. It never escapes the nearest SELECT parenthesis scope.
    if (visible.empty() && !rowSourceArgument && !joinScope)
      partialScope();
  }
  std::size_t rowFunctionArgumentClosings() {
    if ((dialect != Dialect::SQLServer && dialect != Dialect::PostgreSQL && dialect != Dialect::SQLite &&
         dialect != Dialect::Oracle) ||
        before.size() < 3) return 0;
    const auto next = nextCompletionToken();
    if (next != tokens.end() && next->kind != TokenKind::End && !isSymbol(*next, ";")) return 0;
    std::size_t closed = 0, arguments = 1;
    for (auto index = before.size(); index > 2; --index) {
      stop();
      const auto &token = before[index - 1];
      if (isSymbol(token, ")")) ++closed;
      else if (isSymbol(token, "(")) {
        if (closed) {
          --closed;
          continue;
        }
        auto name = index - 2;
        // A derived table also needs an alias and possibly a join predicate.
        // Leave the complete frame to the query recovery pass.
        if ((wordAt(before, name, "LATERAL") || wordAt(before, name, "APPLY")) &&
            (wordAt(before, index, "SELECT") || wordAt(before, index, "WITH"))) return 0;
        if (!ident(before[name]) || (dialect == Dialect::SQLite && !sqliteJsonWalkKind(before[name].value)))
          return 0;
        if (dialect == Dialect::Oracle && wordAt(before, name, "COLUMNS")) {
          ++arguments;
          continue;
        }
        while (name >= 2 && isSymbol(before[name - 1], ".") && ident(before[name - 2]))
          name -= 2;
        if (!name) return 0;
        if ((dialect == Dialect::SQLite || dialect == Dialect::Oracle) && isSymbol(before[name - 1], ","))
          return arguments;
        if (before[name - 1].kind != TokenKind::Word) return 0;
        const auto lead = fold(before[name - 1].value);
        if (lead == "FROM" || lead == "JOIN" ||
            ((dialect == Dialect::SQLServer || dialect == Dialect::Oracle) && lead=="APPLY") ||
            (dialect != Dialect::SQLServer && (lead == "LATERAL" || lead == "USING")))
          return arguments;
        return 0;
      } else if (isSymbol(token, ";")) break;
    }
    return 0;
  }
  const ModelExpression &oracleMacroActual(const ModelStatement &query, ExprId id) const {
    const auto &argument=query.expressions.at(id);
    return argument.kind==ExprKind::NamedArgument ? query.expressions.at(argument.operands.front()) : argument;
  }
  void findOracleMacroOperand(const ModelStatement &query, std::size_t at) {
    for (const auto &call : query.expressions) {
      stop();
      if (!call.oracleMacroExpansion || call.origin.begin>at || at>=call.origin.end) continue;
      for (const auto id : call.operands) {
        const auto &operand=oracleMacroActual(query,id);
        if (!operand.oracleMacroOperand || operand.origin.begin>at || at>=operand.origin.end) continue;
        oracleMacroOperand=operand.oracleMacroOperand->kind;
        if (oracleMacroOperand==OracleMacroOperandKind::ColumnNames && operand.kind==ExprKind::Call) {
          oracleMacroColumnList=std::any_of(operand.operands.begin(),operand.operands.end(), [&](auto column) {
            const auto range=query.expressions.at(column).origin;
            return range.begin<=at && at<range.end;
          });
          for (const auto arg : call.operands) {
            const auto &descriptor=oracleMacroActual(query,arg).oracleMacroOperand;
            if (descriptor && descriptor->relation) oracleMacroInputTables.push_back(descriptor->relation.get());
          }
        }
        return;
      }
    }
  }
  bool oracleMacroOperandGrammar() {
    if (dialect==Dialect::Oracle && oracleMacroOperand==OracleMacroOperandKind::Scalar && catalog &&
        nameSite.callArgument && !nameSite.callArgument->procedure &&
        !nameSite.callArgument->associationPresent && nameSite.callArgument->precedingNames.empty()) {
      const auto &site=*nameSite.callArgument;
      const auto &context=routineQueryContext ? *routineQueryContext : names;
      if (context.environment==SemanticEnvironment::Sql) {
        const auto candidates=catalog->findRoutines(context,site.routine,false);
        if (candidates.size()==1 && candidates.front().oracleSqlMacro && candidates.front().parameters &&
            site.index<candidates.front().parameters->size() &&
            featureStatus(dialect,options.language,oracleMacroFeature(*candidates.front().oracleSqlMacro))==FeatureStatus::Available)
          oracleMacroOperand=candidates.front().parameters->at(site.index).oracleMacroOperand;
      }
    }
    if (oracleMacroOperand==OracleMacroOperandKind::Scalar) return false;
    if (oracleMacroOperand==OracleMacroOperandKind::Relation) {
      namedCallArgumentGrammar();
      expect=Expect::Relation;
      return true;
    }
    expect=Expect::FixedKeywords;
    if (oracleMacroColumnList) {
      if (!qualifier.empty()) return true;
      std::size_t count=0;
      for (const auto *table : oracleMacroInputTables)
        for (const auto &column : table->columns) {
          stop();
          if (++count>options.maxCatalogEntries) {
            result.truncated=true;
            return true;
          }
          add(column.name, spelling(column.name, quotedPrefix), "macro table column", CompletionKind::Column, 150);
        }
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto next=nextCompletionToken();
      const bool opened=next!=tokens.end() && isSymbol(*next,"(");
      add("COLUMNS", opened ? "COLUMNS" : "COLUMNS()", "SQL macro column names", CompletionKind::Snippet, 155, opened ? 7 : 8);
    }
    return true;
  }
  void partialScope() {
    std::vector<std::size_t> levels(tokens.size());
    std::vector<std::size_t> open;
    std::size_t at = 0;
    for (; at < tokens.size() && tokens[at].range.begin < result.replacement.begin; ++at) {
      if ((at & 63u) == 0) stop();
      const auto &token = tokens[at];
      levels[at] = open.size();
      if (isSymbol(token, "(")) open.push_back(at);
      else if (isSymbol(token, ")") && !open.empty()) open.pop_back();
    }
    auto level = open.size();
    for (std::size_t i = at; i < tokens.size(); ++i) {
      if ((i & 63u) == 0) stop();
      levels[i] = level;
      if (isSymbol(tokens[i], "(")) ++level;
      else if (isSymbol(tokens[i], ")") && level) --level;
    }
    // Scalar parentheses do not introduce a relation namespace. Walk back to
    // the nearest SELECT whose opening scope still encloses the cursor.
    std::size_t start = 0;
    std::size_t queryLevel = 0;
    for (std::size_t i = at; i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      const auto depth = levels[i];
      if (depth > open.size() || (depth && i <= open[depth - 1])) continue;
      if (wordAt(tokens, i, "SELECT") || isSymbol(tokens[i], ";")) {
        start = i;
        queryLevel = depth;
        break;
      }
    }
    static const std::set<std::string> clauses = {
        "WHERE", "GROUP", "HAVING", "ORDER", "WINDOW", "QUALIFY", "LIMIT", "OFFSET",
        "FETCH", "RETURNING", "OUTPUT", "SET", "VALUES", "UNION", "EXCEPT", "INTERSECT",
        "FOR", "LOCK", "END"};
    static const std::set<std::string> joinWords = {
        "JOIN", "LEFT", "RIGHT", "INNER", "OUTER", "CROSS", "FULL", "ON", "USING", "APPLY"};
    const auto canName = [&](std::size_t i) {
      if (i >= tokens.size() || !ident(tokens[i])) return false;
      if (tokens[i].kind == TokenKind::Identifier) return true;
      const auto word = fold(tokens[i].value);
      return !clauses.count(word) && !joinWords.count(word) &&
          word != "FROM" && word != "AS" && word != "SELECT" &&
          word != "PARTITION" && word != "SUBPARTITION";
    };
    // Keep token offsets for edits and scope boundaries, but ignore
    // comments when reading a source, its qualifiers and its alias.
    const auto significant = [&](std::size_t pos) {
      while (pos < tokens.size() && tokens[pos].kind == TokenKind::Comment) {
        if ((pos & 63u) == 0) stop();
        ++pos;
      }
      return pos;
    };
    // If several errors prevented the parser retry, limit an ON
    // predicate to its join chain. SQLite joins comma operands in
    // left-to-right order, while other frontends bind JOIN first.
    std::optional<std::size_t> chain;
    bool inFrom = false, inOn = false;
    for (auto i = start; i < at; ++i) {
      if ((i & 63u) == 0) stop();
      if (levels[i] != queryLevel) continue;
      const auto &t = tokens[i];
      const auto word = t.kind == TokenKind::Word ? fold(t.value) : std::string{};
      if (word == "FROM") {
        inFrom = true;
        inOn = false;
        chain.reset();
      } else if (inFrom && clauses.count(word)) {
        inFrom = inOn = false;
      } else if (inFrom && isSymbol(t, ",")) {
        chain = i;
        inOn = false;
      } else if (inFrom && word == "JOIN") inOn = false;
      else if (inFrom && word == "ON") inOn = true;
    }
    const bool afterComma = inOn && chain && dialect != Dialect::SQLite;
    bool fromList = afterComma;
    for (std::size_t i = afterComma ? *chain : start; i < tokens.size(); ++i) {
      stop();
      const auto &token = tokens[i];
      if (levels[i] < queryLevel || (levels[i] == queryLevel &&
          (isSymbol(token, ")") || (i != start && isSymbol(token, ";"))))) break;
      if (levels[i] != queryLevel) continue;
      const auto word = token.kind == TokenKind::Word ? fold(token.value) : std::string{};
      // An unfinished set operand cannot see aliases from a later
      // sibling SELECT. Check the query start at this depth rather than
      // treating every EXCEPT (including wildcard exclusions) as a boundary.
      if (word == "SELECT" && i != start && wordAt(tokens, start, "SELECT")) break;
      if (inOn && i >= at && (word == "JOIN" || word == "APPLY" || isSymbol(token, ","))) break;
      if (clauses.count(word)) fromList = false;
      if (word == "FROM" || word == "JOIN" || word == "APPLY") fromList = true;
      if (word != "FROM" && word != "JOIN" && word != "APPLY" &&
          word != "UPDATE" && word != "INTO" && !(fromList && isSymbol(token, ","))) continue;
      std::size_t j = significant(i + 1);
      while (wordAt(tokens, j, "ONLY") || wordAt(tokens, j, "LATERAL") ||
             wordAt(tokens, j, "IGNORE") || wordAt(tokens, j, "LOW_PRIORITY"))
        j = significant(j + 1);
      if (!canName(j)) continue;
      ModelTable table;
      table.name.push_back(canonical(tokens[j]));
      j = significant(j + 1);
      while (j < tokens.size() && isSymbol(tokens[j], ".")) {
        const auto part = significant(j + 1);
        if (part >= tokens.size() || !ident(tokens[part])) break;
        table.name.push_back(canonical(tokens[part]));
        j = significant(part + 1);
      }
      if (j < tokens.size() && isSymbol(tokens[j], "(") && fromList)
        continue; // An unfinished row function requires its result schema from the parser.
      if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
          j < tokens.size() && isSymbol(tokens[j], "@"))
        continue; // A local table of the same name cannot describe a remote relation.
      while (wordAt(tokens, j, "PARTITION") || wordAt(tokens, j, "SUBPARTITION")) {
        j = significant(j + 1);
        if (wordAt(tokens, j, "FOR")) j = significant(j + 1);
        if (j >= tokens.size() || !isSymbol(tokens[j], "(")) break;
        int pDepth = 1;
        ++j;
        while (j < tokens.size() && pDepth > 0) {
          if (isSymbol(tokens[j], "(")) ++pDepth;
          else if (isSymbol(tokens[j], ")")) --pDepth;
          ++j;
        }
        j = significant(j);
      }
      if (wordAt(tokens, j, "AS")) j = significant(j + 1);
      if (canName(j)) table.alias = canonical(tokens[j]);
      auto alias = table.alias.empty() ? table.name.back() : table.alias;
      if (alias == marker) continue;
      const auto previous = std::find_if(visible.begin(), visible.end(), [&](const auto &relation) {
        return relationKey(relation.alias) == relationKey(alias);
      });
      VisibleRelation next{std::move(alias), std::move(table)};
      if (previous == visible.end() || distinguishSources(*previous, next))
        visible.push_back(std::move(next));
    }
  }
  bool windowReferenceGrammar() {
    if (windowReference==WindowReference::None) return false;
    const bool copied=windowReference==WindowReference::Copy;
    const bool sqlServer = sqlServerNamedWindowCompletion();
    bool partitions=false,ordering=false,frame=false;
    if (copied && windowOpening && *windowOpening >= 2 &&
        wordAt(before, *windowOpening - 1, "OVER") && sqlServerExactOrderedSetAt(*windowOpening - 2))
      return false;
    if (copied) {
      auto i=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
          [](const Token &token,std::size_t at) { return token.range.begin<at; });
      std::size_t depth=0;
      for (;i!=tokens.end();++i) {
        stop();
        if (isSymbol(*i,"(")) { ++depth; continue; }
        if (isSymbol(*i,")")) {
          if (!depth) break;
          --depth;
          continue;
        }
        if (!depth && i->kind==TokenKind::Word) {
          const auto word=fold(i->value);
          if (word=="FROM" || word=="WHERE" || word=="WINDOW") break;
          partitions|=word=="PARTITION";
          ordering|=word=="ORDER";
          frame|=word=="ROWS" || word=="RANGE" || word=="GROUPS";
        }
      }
    }
    const bool declaration = copied && sqlServer && windowOpening && namedWindowDefinition(*windowOpening);
    if (namedWindowCompletion() && cursorQuery && (sqlServer || !partitions))
      for (const auto &window:cursorQuery->namedWindows) {
        stop();
        if (declaration) {
          const auto declared = canonical(before[*windowOpening - 2]);
          const bool same = options.language.sqlServerCaseSensitiveIdentifiers.value_or(false) ?
              window.name == declared : fold(window.name) == fold(declared);
          if (same) continue;
        }
        if (copied && ((!sqlServer && !window.specification.frameUnit.empty()) ||
            (frame && !window.specification.frameUnit.empty()) ||
            (partitions && window.specification.partitions) ||
            (ordering && !window.specification.ordering.empty()))) continue;
        add(window.name,spelling(window.name,quotedPrefix),"named window in this SELECT",CompletionKind::Alias,155);
      }
    if (copied) {
      if (quotedPrefix) { expect=Expect::FixedKeywords; return true; }
      return false; // Inline clauses remain available at the same cursor site.
    }
    expect=Expect::FixedKeywords;
    if (!quotedPrefix && options.snippets)
      for (const std::string clause:{"PARTITION BY","ORDER BY"}) {
        const auto specification="("+clause+" )";
        add(clause,specification,"inline window specification",CompletionKind::Keyword,140,specification.size()-1);
      }
    return true;
  }
  bool windowGrammar() {
    if (!windowOpening || quotedPrefix || parameterPrefix || !qualifier.empty() ||
        openColumnList()!=windowOpening) return false;
    const auto start=*windowOpening+1,n=before.size();
    const auto word=[&](std::size_t i,std::string_view value) { return wordAt(before,i,value); };
    const auto offer=[&](std::vector<std::string> choices) {
      keywordChoices=std::move(choices);
      expect=Expect::FixedKeywords;
      return true;
    };
    const bool exclusionSupported=dialect==Dialect::PostgreSQL || dialect==Dialect::SQLite;
    const bool nullPlacement=exclusionSupported || dialect==Dialect::Oracle || dialect==Dialect::Db2;
    bool frameAllowed = true;
    if (dialect == Dialect::Db2 && *windowOpening) {
      if (const auto end = windowCallEnd(*windowOpening - 1)) {
        const auto open = openingParenthesis(*end);
        if (open && *open && before[*open - 1].kind == TokenKind::Word &&
            (*open < 2 || !isSymbol(before[*open - 2], ".")))
          frameAllowed = !db2WindowForbidsFrame(fold(before[*open - 1].value));
      }
    }
    const bool analytic = *windowOpening >= 2 && word(*windowOpening - 1, "OVER") &&
        sqlServerExactOrderedSetAt(*windowOpening - 2);
    if (analytic) {
      if (start == n) return offer({"PARTITION BY"});
      if (n == start + 1 && word(start, "PARTITION")) return offer({"BY"});
      return false;
    }
    if (start==n) return offer({"PARTITION BY","ORDER BY"});
    const auto last=n-1;
    std::optional<std::size_t> frame,separator;
    bool ordered=false,partitioned=false,exclusion=false;
    std::size_t depth=0;
    for (auto i=start;i<n;++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) { ++depth; continue; }
      if (isSymbol(before[i],")") && depth) { --depth; continue; }
      if (depth) continue;
      ordered|=word(i,"ORDER") && word(i+1,"BY");
      partitioned|=word(i,"PARTITION") && word(i+1,"BY");
      if (!frame && (word(i,"ROWS") || word(i,"RANGE") || word(i,"GROUPS"))) frame=i;
      if (frame && word(i,"AND")) separator=i;
      exclusion|=word(i,"EXCLUDE");
    }
    if (exclusion) {
      if (!exclusionSupported || !frame) return false;
      if (word(last,"EXCLUDE")) return offer({"NO OTHERS","CURRENT ROW","GROUP","TIES"});
      if (last>start && word(last-1,"EXCLUDE") && word(last,"NO")) return offer({"OTHERS"});
      if (last>start && word(last-1,"EXCLUDE") && word(last,"CURRENT")) return offer({"ROW"});
      return false;
    }
    const auto finishedExpression=[&] {
      const auto &token=before[last];
      if (token.kind==TokenKind::Number || token.kind==TokenKind::String || token.kind==TokenKind::Parameter ||
          isSymbol(token,")") || isSymbol(token,"]")) return true;
      if (!ident(token)) return false;
      for (const auto *operatorWord:{"BY","AND","OR","IS","LIKE","NOT","WHEN","THEN","ELSE","COLLATE"})
        if (word(last,operatorWord)) return false;
      return true;
    };
    if (!frame) {
      if (word(last,"PARTITION") || word(last,"ORDER")) return offer({"BY"});
      if (word(last,"NULLS")) return ordered && nullPlacement?offer({"FIRST","LAST"}):false;
      if (!finishedExpression()) return false;
      if (!ordered)
        return (partitioned || (n==start+1 && ident(before[start])))?offer({"ORDER BY"}):false;
      const bool hasNullPlacement=word(last,"FIRST") || word(last,"LAST");
      std::vector<std::string> choices;
      const bool inherited = nameSite.db2OrderSite == Db2OrderSite::AfterDesignator;
      if (!inherited && !hasNullPlacement && !word(last,"ASC") && !word(last,"DESC"))
        choices={"ASC","DESC"};
      if (!inherited && !hasNullPlacement && nullPlacement) {
        choices.push_back("NULLS FIRST");
        choices.push_back("NULLS LAST");
      }
      if (frameAllowed) {
        choices.push_back("ROWS");
        choices.push_back("RANGE");
        if (exclusionSupported) choices.push_back("GROUPS");
      }
      return offer(std::move(choices));
    }

    const bool between=word(*frame+1,"BETWEEN");
    const bool ending=between && separator.has_value();
    const auto begin=ending?*separator+1:*frame+1+std::size_t(between);
    const bool startFollowing=ending && *separator>*frame+1 && word(*separator-1,"FOLLOWING");
    const bool startCurrent=ending && *separator>*frame+1 && word(*separator-1,"ROW");
    if (begin==n) {
      if (ending)
        return startFollowing?offer({"UNBOUNDED FOLLOWING"}):offer({"CURRENT ROW","UNBOUNDED FOLLOWING"});
      if (between) return offer({"UNBOUNDED PRECEDING","CURRENT ROW"});
      return offer({"BETWEEN","UNBOUNDED PRECEDING","CURRENT ROW"});
    }
    if (last==begin && word(last,"UNBOUNDED")) return offer({ending?"FOLLOWING":"PRECEDING"});
    if (last==begin && word(last,"CURRENT")) return offer({"ROW"});
    if (word(last,"PRECEDING") || word(last,"FOLLOWING") || word(last,"ROW")) {
      if (between && !ending) return offer({"AND"});
      if (exclusionSupported) return offer({"EXCLUDE"});
      return false;
    }
    if (finishedExpression()) {
      if (dialect==Dialect::SQLServer && word(*frame,"RANGE")) return offer({});
      if (!between) return offer({"PRECEDING"});
      if (ending && (startFollowing || startCurrent)) return offer({"FOLLOWING"});
      return offer({"PRECEDING","FOLLOWING"});
    }
    return false;
  }
  bool fetchGrammar() {
    const bool sqlServer = dialect == Dialect::SQLServer;
    if ((!sqlServer && dialect != Dialect::PostgreSQL && dialect != Dialect::Oracle) ||
        before.size() < 3) return false;
    const auto word = [&](std::size_t i, std::string_view text) {
      return before[i].kind == TokenKind::Word && fold(before[i].value) == text;
    };
    auto index = before.size() - 1;
    const bool afterWith = word(index, "WITH");
    if (afterWith && sqlServer) return false;
    index -= afterWith;
    if (index < 2 || (!word(index, "ROWS") && !word(index, "ROW"))) return false;
    --index;
    if (before[index].kind == TokenKind::Number || before[index].kind == TokenKind::Parameter) {
      if (index == 0) return false;
      --index;
    }
    if (index < 1 || (!word(index, "FIRST") && !word(index, "NEXT")) || !word(index - 1, "FETCH"))
      return false;
    keywordChoices = afterWith ? std::vector<std::string>{"TIES"} :
                     sqlServer ? std::vector<std::string>{"ONLY"} : std::vector<std::string>{"ONLY", "WITH TIES"};
    expect = Expect::FixedKeywords;
    return true;
  }
  bool selectIntoGrammar() {
    if (!routineHeader || before.empty() ||
        (!mysql(dialect) && dialect != Dialect::PostgreSQL && dialect != Dialect::Oracle)) return false;
    std::size_t start = before.size();
    while (start > 0 && !(before[start - 1].kind == TokenKind::Symbol && before[start - 1].value == ";"))
      --start;
    const auto last = fold(before.back().value);
    if (last != "INTO" && last != "STRICT" && last != "," && last != ".") return false;
    bool query = false, targets = false;
    unsigned depth = 0;
    for (std::size_t i = start; i < before.size(); ++i) {
      if ((i & 255u) == 0) stop();
      const auto &token = before[i];
      if (token.kind == TokenKind::Symbol && token.value == "(") { ++depth; continue; }
      if (token.kind == TokenKind::Symbol && token.value == ")" && depth) { --depth; continue; }
      if (depth || token.kind != TokenKind::Word) continue;
      const auto word = fold(token.value);
      if (!query && (word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE"))
        return false;
      if (word == "SELECT") query = true;
      if (query && word == "INTO" && i > start && fold(before[i - 1].value) != "AS" &&
          before[i - 1].value != ".") targets = true;
      else if (targets && (word == "FROM" || word == "WHERE" || word == "GROUP" ||
                           word == "HAVING" || word == "ORDER" || word == "LIMIT" ||
                           word == "OFFSET" || word == "FETCH" || word == "FOR"))
        return false;
    }
    if (!targets) return false;
    expect = Expect::VariableTarget;
    if (dialect == Dialect::MySQL && last == "INTO" && !quotedPrefix && !parameterPrefix)
      keywordChoices = {"OUTFILE", "DUMPFILE"};
    return true;
  }
  bool pgDiagnosticsGrammar() {
    if (!routineHeader || dialect != Dialect::PostgreSQL || before.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view value) {
      return i < before.size() && before[i].kind == TokenKind::Word && fold(before[i].value) == value;
    };
    const auto count = before.size();
    auto start = count;
    while (start > 0 && !word(start - 1, "GET")) {
      const auto &t = before[--start];
      if (t.kind == TokenKind::Symbol && t.value == ";") return false;
    }
    if (!start) return false;
    if (start > 1) {
      const auto previous = start - 2;
      if (!word(previous, "BEGIN") && !word(previous, "THEN") && !word(previous, "ELSE") &&
          !word(previous, "LOOP") &&
          !(before[previous].kind == TokenKind::Symbol && before[previous].value == ";"))
        return false;
    }
    if (start == count) {
      keywordChoices = {"DIAGNOSTICS", "CURRENT DIAGNOSTICS", "STACKED DIAGNOSTICS"};
      expect = Expect::FixedKeywords;
      return true;
    }
    const bool stacked = word(start, "STACKED");
    if (stacked || word(start, "CURRENT")) {
      ++start;
      if (start == count) {
        keywordChoices = {"DIAGNOSTICS"};
        expect = Expect::FixedKeywords;
        return true;
      }
    }
    if (!word(start, "DIAGNOSTICS")) return false;
    if (start + 1 == count || before.back().value == "," || before.back().value == ".") {
      expect = Expect::VariableTarget;
      return true;
    }
    if (before.back().kind != TokenKind::Symbol ||
        (before.back().value != "=" && before.back().value != ":=")) return false;
    const auto area = stacked ? PgDiagnosticArea::Stacked : PgDiagnosticArea::Current;
    for (const auto &field : pgDiagnosticFields)
      if (field.available(area)) keywordChoices.push_back(field.spelling);
    expect = Expect::FixedKeywords;
    return true;
  }
  bool temporalGrammar() {
    if (dialect == Dialect::SQLite || before.empty()) return false;
    const auto n = before.size();
    if (n >= 2 && before.back().value == "(" && before[n-2].kind == TokenKind::Word &&
        (n == 2 || before[n-3].value != ".")) {
      const auto function = fold(before[n-2].value);
      const auto date = dateFunctionSyntax({dialect, options.language.extension}, function);
      if (date && date->usesPart(date->maxArgs) && options.language.sqlServerAtLeast(date->sqlServerSince)) {
        date->visitParts(function, [&](auto spelling, auto unit) {
          add(std::string(spelling), std::string(spelling), std::string(date->label()) + " " + std::string(unit),
              CompletionKind::Keyword, spelling == unit ? 90 : 72);
        });
        const bool dateFirst = date->units == DateFunctionSyntax::Units::Dameng && function == "DATE_PART";
        expect = date->minArgs == date->maxArgs && !dateFirst ? Expect::FixedKeywords : Expect::Expression;
        return true;
      }
    }
    if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
        options.language.sqlServerAtLeast(11) && options.snippets && !quotedPrefix &&
        isSymbol(before.back(), ",")) {
      // Recover the current argument, ignoring nested commas. Do not
      // suppress expression or column completion at other positions.
      unsigned commas = 0, depth = 0;
      const auto limit = n > 512 ? n - 512 : 0;
      for (auto i = n; i > limit; ) {
        const auto &token = before[--i];
        if (isSymbol(token, ";")) break;
        if (isSymbol(token, ")")) ++depth;
        else if (isSymbol(token, "(")) {
          if (depth) { --depth; continue; }
          if (!i || before[i-1].kind != TokenKind::Word || (i >= 2 && isSymbol(before[i-2], "."))) break;
          const auto *fn = sqlServerConstructor(fold(before[i-1].value));
          if (fn && fn->precisionArgument && commas + 1 == fn->maxArgs) {
            for (int scale = 0; scale <= 7; ++scale) {
              const auto text = std::to_string(scale);
              add(text, text, "SQL Server · fractional second precision", CompletionKind::Snippet, 100);
            }
          }
          break;
        } else if (!depth && isSymbol(token, ",")) ++commas;
      }
    }
    // PostgreSQL accepts arbitrary text expressions, including columns.
    // Offer string snippets without taking over ordinary name completion.
    if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
        !quotedPrefix && n >= 2 && before.back().value == "(" && before[n-2].kind == TokenKind::Word &&
        options.snippets && (n >= 3 && before[n-3].value == "." ?
          n >= 4 && wordAt(before, n-4, "PG_CATALOG") && (n == 4 || before[n-5].value != ".") :
          postgresCatalogOperatorsFirst(names))) {
      const auto name = fold(before[n-2].value);
      if (name == "DATE_TRUNC" || name == "DATE_PART") {
        const auto offer = [&](std::string_view field) {
          add(std::string(field), "'" + std::string(field) + "'", "PostgreSQL " + name + " field",
              CompletionKind::Snippet, 95);
        };
        for (auto field : postgresTruncationFields) offer(field);
        if (name == "DATE_PART")
          for (auto field : postgresPartExtraFields) offer(field);
      } else if (name == "DATE_BIN" && options.language.postgresAtLeast(14)) {
        for (const auto *stride : {"1 second", "1 minute", "15 minutes", "1 hour", "1 day", "1 week"}) {
          const auto text = std::string("INTERVAL '") + stride + "'";
          add(text, text, "PostgreSQL DATE_BIN stride", CompletionKind::Snippet, 95);
        }
      }
    }
    if (dialect == Dialect::SQLServer) return false;
    auto word=[&](std::size_t i){return i<before.size() && before[i].kind==TokenKind::Word?fold(before[i].value):std::string{};};
    auto keywords=[&](std::vector<std::string> words){keywordChoices=std::move(words);expect=Expect::FixedKeywords;return true;};
    std::vector<std::size_t> open;
    for(std::size_t i=0;i<before.size();++i) {
      if((i&255u)==0)stop();
      if(before[i].value=="("){if(open.size()>=256)return false;open.push_back(i);}
      else if(before[i].value==")" && !open.empty())open.pop_back();
    }
    if (options.language.extension == SqlExtension::Dameng && options.snippets && !quotedPrefix &&
        !open.empty() && open.back() > 0 && word(open.back()-1) == "DATE_PART" &&
        (open.back() < 2 || !isSymbol(before[open.back()-2], ".")) && isSymbol(before.back(), ",") &&
        open.back() + 2 < n) {
      int depth = 0;
      bool second = true;
      for (auto i = open.back()+1; i+1 < n; ++i) {
        if ((i & 255u) == 0) stop();
        if (isSymbol(before[i], "(")) ++depth;
        else if (isSymbol(before[i], ")")) --depth;
        else if (!depth && isSymbol(before[i], ",")) { second = false; break; }
      }
      if (second) {
        for (const auto &part : damengDateParts) {
          const auto label = std::string(part.spelling);
          add(label, "'" + label + "'", "DM8 DATE_PART · " + std::string(part.unit),
              CompletionKind::Snippet, part.spelling == part.unit ? 95 : 75);
        }
      }
    }
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
        options.snippets && !quotedPrefix && !open.empty() && open.back() > 0 && isSymbol(before.back(), ",") &&
        oracleRounding(word(open.back()-1)) &&
        (!oracleDirectedRounding(word(open.back()-1)) || options.language.oracleAtLeast(23)) &&
        (open.back() < 2 || !isSymbol(before[open.back()-2], "."))) {
      // The format slot follows exactly one argument. Commas inside calls
      // (e.g. ADD_MONTHS) do not advance the enclosing function's slot.
      const auto first = open.back() + 1;
      bool format = first < n - 1;
      int depth = 0;
      for (auto i = first; i + 1 < n && format; ++i) {
        if ((i & 255u) == 0) stop();
        if (isSymbol(before[i], "(")) ++depth;
        else if (isSymbol(before[i], ")")) --depth;
        else if (!depth && isSymbol(before[i], ",")) format = false;
      }
      if (format && ((first + 2 == n && before[first].kind == TokenKind::Number) ||
                     word(first) == "MONTHS_BETWEEN" || word(first) == "TO_NUMBER")) format = false;
      if (format) {
        for (const auto &model : oracleDateModels) {
          const auto label = std::string(model.text);
          const auto detail = model.unit == OracleDateUnit::TerritoryWeek ?
              "Oracle · start of week (NLS_TERRITORY)" : "Oracle · date format";
          add(label, "'" + label + "'", detail, CompletionKind::Snippet, 90);
        }
      }
    }
    if(!open.empty() && open.back()>0 && word(open.back()-1)=="EXTRACT") {
      const auto start=open.back()+1;
      if(start==before.size()) {
        std::vector<std::string> fields={"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND"};
        if(dialect==Dialect::PostgreSQL)for(auto f:{"CENTURY","DECADE","DOW","DOY","EPOCH","ISODOW","ISOYEAR","JULIAN","MICROSECONDS","MILLENNIUM","MILLISECONDS","QUARTER","TIMEZONE","TIMEZONE_HOUR","TIMEZONE_MINUTE","WEEK"})fields.push_back(f);
        else if (options.language.extension == SqlExtension::Dameng) {
          fields.assign(damengExtractFields.begin(), damengExtractFields.end());
          add("WEEK", "WEEK", "DM8 EXTRACT requires COMPATIBLE_MODE=4", CompletionKind::Keyword, 80);
        }
        else if(dialect==Dialect::Oracle)for(auto f:{"TIMEZONE_HOUR","TIMEZONE_MINUTE","TIMEZONE_REGION","TIMEZONE_ABBR"})fields.push_back(f);
        else if (dialect == Dialect::Firebird) {
          fields.assign(firebirdExtractFields.begin(), firebirdExtractFields.end());
          if (featureStatus(dialect, options.language, SqlFeature::AtTimeZone) == FeatureStatus::Available)
            fields.insert(fields.end(), firebirdTimeZoneExtractFields.begin(), firebirdTimeZoneExtractFields.end());
        }
        else for(int i=1;i<=static_cast<int>(IntervalUnit::SecondMicrosecond);++i)fields.push_back(intervalUnitName(static_cast<IntervalUnit>(i)));
        return keywords(std::move(fields));
      }
      if(start+1==before.size())return keywords({"FROM"});
      if(word(start+1)=="FROM"){expect=Expect::Expression;return true;}
    }
    // This is a bounded recovery for the qualifier slot, never a substitute
    // for parsing the expression. Incomplete expressions keep ordinary names.
    const auto low=before.size()>256?before.size()-256:0;
    for(std::size_t n=before.size();n>low;--n) {
      const auto head=n-1;
      if(before[head].value==";")break;
      const auto boundary=word(head);
      if(boundary=="SELECT" || boundary=="FROM" || boundary=="WHERE" || boundary=="GROUP" || boundary=="ORDER" || boundary=="HAVING" || boundary=="LIMIT" || boundary=="AS" || boundary=="WHEN" || boundary=="THEN" || boundary=="ELSE" || boundary=="ON")break;
      if(word(head)!="INTERVAL")continue;
      auto i=head+1;
      const bool dm = options.language.extension == SqlExtension::Dameng;
      const bool oracle = dialect == Dialect::Oracle && options.language.extension == SqlExtension::None;
      const auto oracleTypeSlot = [&] {
        if (!oracle || !head) return false;
        if (word(head - 1) == "AS")
          return !open.empty() && open.back() && word(open.back() - 1) == "CAST";
        if (!ident(before[head - 1])) return false;
        for (auto j = head; j > low; --j) {
          if (before[j - 1].value == ";" || word(j - 1) == "SELECT" || word(j - 1) == "DEFAULT") return false;
          if (word(j - 1) == "TABLE") return true;
        }
        return false;
      };
      if (i >= before.size()) {
        if (oracleTypeSlot()) return keywords({"YEAR","DAY"});
        if (dm && head && word(head - 1) != "SELECT")
          return keywords({"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND"});
        return false;
      }
      if(mysql(dialect)) {
        int nesting=0;for(std::size_t j=i;j<before.size();++j){if(before[j].value=="(")++nesting;else if(before[j].value==")")--nesting;}
        const auto &last=before.back();
        for(int u=1;u<=static_cast<int>(IntervalUnit::SecondMicrosecond);++u)
          if(word(before.size()-1)==intervalUnitName(static_cast<IntervalUnit>(u)))return false;
        if(nesting!=0 || (last.kind!=TokenKind::Number && last.kind!=TokenKind::String && !ident(last) && last.value!=")"))return false;
        std::vector<std::string> units;for(int u=1;u<=static_cast<int>(IntervalUnit::SecondMicrosecond);++u)units.push_back(intervalUnitName(static_cast<IntervalUnit>(u)));
        return keywords(std::move(units));
      }
      if(before[i].value=="(") {if(i+2>=before.size() || before[i+2].value!=")")return false;i+=3;}
      if (i >= before.size()) return false;
      const bool literal = before[i].kind == TokenKind::String;
      if (!dm && !literal && !oracleTypeSlot()) return false;
      if (literal) ++i;
      if (i == before.size()) {
        if (dm || oracle) return keywords({"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND"});
        return keywords({"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND","AS","FROM"});
      }
      IntervalField leading=IntervalField::None;
      for(int f=1;f<=static_cast<int>(IntervalField::Second);++f)if(word(i)==intervalFieldName(static_cast<IntervalField>(f)))leading=static_cast<IntervalField>(f);
      if(leading==IntervalField::None)return false;
      ++i;
      if(i<before.size() && before[i].value=="(") {while(i<before.size() && before[i].value!=")")++i;if(i==before.size())return false;++i;}
      if (i == before.size()) {
        if (leading == IntervalField::Second || ((dm || oracle) && leading == IntervalField::Month)) return false;
        if (!literal) return keywords({"TO"});
        return keywords({"TO","AS","FROM"});
      }
      if(word(i)=="TO" && i+1==before.size()) {
        if (oracle && !literal) {
          if (leading == IntervalField::Day) return keywords({"SECOND"});
          if (leading == IntervalField::Year) return keywords({"MONTH"});
          return false;
        }
        std::vector<std::string> fields;
        for(int f=static_cast<int>(leading)+1;f<=static_cast<int>(IntervalField::Second);++f) {
          if(static_cast<int>(leading)<=static_cast<int>(IntervalField::Month) && f>static_cast<int>(IntervalField::Month))break;
          fields.push_back(intervalFieldName(static_cast<IntervalField>(f)));
        }
        return keywords(std::move(fields));
      }
      return false;
    }
    return false;
  }
  std::optional<std::size_t> openingParenthesis(std::size_t beforeEnd) {
    std::size_t depth=0;
    for (auto i=beforeEnd;i>0;) {
      if ((i&63u)==0) stop();
      const auto &token=before[--i];
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value==")") ++depth;
      else if (token.value=="(") {
        if (!depth) return i;
        --depth;
      }
    }
    return {};
  }
  std::optional<std::size_t> openColumnList() { return openingParenthesis(before.size()); }
  void excludeEarlierListColumns(std::size_t opening) {
    bool first=true;
    std::size_t depth=0;
    for (std::size_t i=opening+1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (!depth && first && ident(token)) {
        assignedColumns.insert(key(canonical(token)));
        first=false;
      }
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value=="(") ++depth;
      else if (token.value==")" && depth) --depth;
      else if (!depth && token.value==",") first=true;
    }
  }
  bool conflictColumnGrammar() {
    if ((dialect!=Dialect::PostgreSQL && dialect!=Dialect::SQLite) || before.size()<7 ||
        parameterPrefix || !qualifier.empty()) return false;
    const auto word=[&](std::size_t i,std::string_view value) {
      return before[i].kind==TokenKind::Word && fold(before[i].value)==value;
    };
    if ((!word(0,"INSERT") && !word(0,"WITH") && !(dialect==Dialect::SQLite && word(0,"REPLACE"))) || before.back().kind!=TokenKind::Symbol ||
        (before.back().value!="(" && before.back().value!=",")) return false;
    const auto opening=openColumnList();
    if (!opening || *opening<2 || !word(*opening-2,"ON") || !word(*opening-1,"CONFLICT"))
      return false;
    const auto readTarget=[&](const ModelStatement &statement) {
      if (statement.kind!=StatementKind::Insert || statement.conflicts.empty() || !statement.target)
        return false;
      const auto markerName=canonicalIdentifier(dialect,marker,false);
      const auto arm=std::find_if(statement.conflicts.begin(), statement.conflicts.end(), [&](const auto &item) {
        return std::any_of(item.targets.begin(), item.targets.end(), [&](const auto &target) {
          const auto &expression=statement.expressions.at(target.expression);
          return expression.kind==ExprKind::Name && expression.name.size()==1 && expression.name.front()==markerName;
        });
      });
      if (arm==statement.conflicts.end()) return false;
      if (statement.target->definition)
        for (const auto &column:statement.target->definition->columns) listColumns.push_back(column.name);
      for (const auto &target:arm->targets) {
        const auto &expression=statement.expressions.at(target.expression);
        if (expression.kind==ExprKind::Name && expression.name.size()==1 && expression.name.front()!=markerName)
          assignedColumns.insert(key(expression.name.front()));
      }
      return true;
    };
    if (!cursorQuery || !readTarget(*cursorQuery)) {
      const auto endpoint=before[*opening].range.end;
      auto sql=source.substr(base,endpoint-base)+marker+") DO NOTHING";
      const auto parsedConflict=compile(dialect,std::move(sql),options.language,catalog,names);
      if (!parsedConflict->syntaxValid || parsedConflict->model.roots.size()!=1 ||
          !readTarget(parsedConflict->model.at(parsedConflict->model.roots.front()-1))) return false;
    }
    excludeEarlierListColumns(*opening);
    expect=Expect::ColumnList;
    return true;
  }
  bool conflictAssignmentGrammar() {
    const bool mysqlFamily=mysql(dialect);
    const bool openGauss=featureStatus(dialect, options.language, SqlFeature::OpenGaussDuplicateKey)==FeatureStatus::Available;
    const bool standardConflict=(dialect==Dialect::PostgreSQL && !openGauss) || dialect==Dialect::SQLite ||
        featureStatus(dialect, options.language, SqlFeature::OpenGaussOnConflict)==FeatureStatus::Available;
    if ((!mysqlFamily && !openGauss && !standardConflict) ||
        before.size()<7 || parameterPrefix || qualifier.size()>1) return false;
    const auto word=[&](std::size_t i,std::string_view value) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==value;
    };
    const auto symbol=[&](std::size_t i,std::string_view value) {
      return i<before.size() && before[i].kind==TokenKind::Symbol && before[i].value==value;
    };
    if (!word(0,"INSERT") && !word(0,"WITH") &&
        !((mysqlFamily || dialect==Dialect::SQLite) && word(0,"REPLACE"))) return false;
    if (!symbol(before.size()-1,",") && !symbol(before.size()-1,".") &&
        !word(before.size()-1,"UPDATE") && !word(before.size()-1,"SET")) return false;
    std::size_t depth=0;
    bool sawConflict=false, duplicateKey=false;
    std::optional<std::size_t> start;
    for (std::size_t i=1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) { ++depth; continue; }
      if (symbol(i,")") && depth) { --depth; continue; }
      if (depth) continue;
      if ((mysqlFamily || openGauss) && word(i,"ON") && word(i+1,"DUPLICATE") &&
          word(i+2,"KEY") && word(i+3,"UPDATE")) {
        duplicateKey=true;
        start=i+4;
        break;
      }
      if (standardConflict) {
        if (word(i,"ON") && word(i+1,"CONFLICT")) {
          sawConflict=true;
          start.reset();
        }
        if (sawConflict && word(i,"DO") && word(i+1,"UPDATE") && word(i+2,"SET")) {
          start=i+3;
        }
      }
    }
    if (!start || (!duplicateKey && !qualifier.empty())) return false;
    auto assignment=*start;
    std::set<std::string> assigned;
    for (std::size_t i=*start;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++depth;
      else if (symbol(i,")") && depth) --depth;
      else if (!depth && (word(i,"WHERE") || word(i,"RETURNING") || symbol(i,";"))) return false;
      else if (!depth && symbol(i,",")) {
        auto field=assignment;
        if (duplicateKey && field+2<i && ident(before[field]) && symbol(field+1,".")) field+=2;
        if (field+1>=i || !ident(before[field]) || !symbol(field+1,"=")) return false;
        assigned.insert(key(canonical(before[field])));
        assignment=i+1;
      }
    }
    if (depth || (assignment!=before.size() && (!duplicateKey || qualifier.size()!=1 ||
        assignment+2!=before.size() || !ident(before[assignment]) || !symbol(assignment+1,".")))) return false;
    const auto readTarget=[&](const ModelStatement &statement) {
      const auto action=duplicateKey?ConflictClause::Action::DuplicateKey:ConflictClause::Action::Update;
      if (statement.kind!=StatementKind::Insert || !statement.target ||
          statement.target->name.empty()) return false;
      const auto &target=*statement.target;
      if (!qualifier.empty() && relationKey(qualifier.front())!=relationKey(target.alias.empty()?target.name.back():target.alias))
        return false;
      const auto markerName=canonicalIdentifier(dialect,marker,false);
      const auto arm=std::find_if(statement.conflicts.begin(), statement.conflicts.end(), [&](const auto &item) {
        return item.action==action && std::any_of(item.assignments.begin(),item.assignments.end(), [&](const auto &update) {
          return std::any_of(update.targets.begin(),update.targets.end(), [&](auto id) {
            const auto &field=statement.expressions.at(id);
            return !field.name.empty() && field.name.back()==markerName;
          });
        });
      });
      if (arm==statement.conflicts.end()) return false;
      columnListTarget=target.name;
      if (openGauss && duplicateKey && target.definition && options.language.openGaussMode &&
          options.language.openGaussMode != OpenGaussMode::MySql) {
        const auto &table=*target.definition;
        if (table.primaryKeyKnown)
          for (const auto &column : table.primaryKey) assigned.insert(key(column));
        for (const auto &columns : table.strictUniqueKeys)
          for (const auto &column : columns) assigned.insert(key(column));
      }
      for (const auto &update:arm->assignments)
        for (const auto id:update.targets) {
          const auto &field=statement.expressions.at(id);
          if (!field.name.empty() && field.name.back()!=markerName) assigned.insert(key(field.name.back()));
        }
      return true;
    };
    if (!cursorQuery || !readTarget(*cursorQuery)) {
      const auto endpoint=before[*start-1].range.end;
      auto sql=source.substr(base,endpoint-base)+" "+marker+"=0";
      const auto parsedUpdate=compile(dialect,std::move(sql),options.language,catalog,names);
      if (!parsedUpdate->syntaxValid || parsedUpdate->model.roots.size()!=1 ||
          !readTarget(parsedUpdate->model.at(parsedUpdate->model.roots.front()-1))) return false;
    }
    assignedColumns=std::move(assigned);
    expect=Expect::WriteColumn;
    if (openGauss && duplicateKey && *start==before.size())
      add("NOTHING", "NOTHING", "keep the existing conflicting row", CompletionKind::Keyword, 143);
    return true;
  }
  bool openGaussDuplicateGrammar() {
    if (featureStatus(dialect, options.language, SqlFeature::OpenGaussDuplicateKey)!=FeatureStatus::Available ||
        before.empty() || quotedPrefix || parameterPrefix || !qualifier.empty() || !wordAt(before, 0, "INSERT"))
      return false;
    std::size_t depth=0;
    const auto word=[&](std::size_t i, std::string_view spelling) {
      return i<before.size() && wordAt(before, i, spelling);
    };
    for (std::size_t i=1; i<before.size(); ++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) { ++depth; continue; }
      if (isSymbol(before[i],")") && depth) { --depth; continue; }
      if (depth || !word(i,"ON") || !word(i+1,"DUPLICATE")) continue;
      const auto completed=before.size()-i;
      if (completed==2) keywordChoices={"KEY UPDATE"};
      else if (completed==3 && word(i+2,"KEY")) keywordChoices={"UPDATE"};
      else if (completed==4 && word(i+2,"KEY") && word(i+3,"UPDATE")) keywordChoices={"NOTHING"};
      else if (completed>4 && word(i+2,"KEY") && word(i+3,"UPDATE") && isSymbol(before.back(),"=")) {
        add("VALUES", "VALUES()", "column of the proposed insert row", CompletionKind::Snippet, 156, 7);
        return false;
      } else return false;
      expect=Expect::FixedKeywords;
      return true;
    }
    return false;
  }
  bool conflictActionGrammar() {
    const bool sqlite = dialect == Dialect::SQLite;
    const bool openGauss = featureStatus(dialect, options.language, SqlFeature::OpenGaussOnConflict)==FeatureStatus::Available;
    const auto select = featureStatus(dialect, options.language, SqlFeature::PostgresConflictSelect);
    if ((!sqlite && !openGauss && select == FeatureStatus::Unavailable) || before.empty() ||
        !qualifier.empty() || quotedPrefix || parameterPrefix)
      return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    std::size_t depth = 0;
    bool insert = false;
    std::optional<std::size_t> conflict, action;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) { --depth; continue; }
      if (depth) continue;
      insert |= word(i, "INSERT") || word(i, "REPLACE");
      if (insert && word(i, "ON") && word(i + 1, "CONFLICT")) {
        conflict = i;
        action.reset();
      }
      if (conflict && word(i, "DO")) action = i;
      if (word(i, "RETURNING")) return false;
    }
    if (!conflict || depth) return false;
    const auto last = before.size() - 1;
    const auto targetAt = *conflict + 2;
    const bool target = targetAt < before.size() &&
        (isSymbol(before[targetAt], "(") || (word(targetAt, "ON") && word(targetAt + 1, "CONSTRAINT")));
    if (action == last) {
      keywordChoices = {"NOTHING"};
      if (sqlite || target) keywordChoices.push_back("UPDATE SET");
      if (target && select == FeatureStatus::Available) keywordChoices.push_back("SELECT");
    } else if (word(last, "UPDATE") && last > *conflict && word(last - 1, "DO"))
      keywordChoices = {"SET"};
    else if (word(last, "CONFLICT") && last == *conflict + 1)
      keywordChoices = sqlite ? std::vector<std::string>{"DO NOTHING", "DO UPDATE SET"} :
                                std::vector<std::string>{"ON CONSTRAINT", "DO NOTHING"};
    else if (select == FeatureStatus::Available && action && word(*action + 1, "SELECT")) {
      const auto after = *action + 2;
      if (before.size() == after)
        keywordChoices = {"RETURNING", "WHERE", "FOR UPDATE", "FOR NO KEY UPDATE", "FOR SHARE", "FOR KEY SHARE"};
      else if (!word(after, "FOR")) return false;
      else if (last == after)
        keywordChoices = {"UPDATE", "NO KEY UPDATE", "SHARE", "KEY SHARE"};
      else if (last == after + 1 && word(last, "NO")) keywordChoices = {"KEY UPDATE"};
      else if (last == after + 1 && word(last, "KEY")) keywordChoices = {"SHARE"};
      else if (last == after + 2 && word(after + 1, "NO") && word(last, "KEY")) keywordChoices = {"UPDATE"};
      else if ((last == after + 1 && (word(last, "SHARE") || word(last, "UPDATE"))) ||
               (last == after + 2 && word(after + 1, "KEY") && word(last, "SHARE")) ||
               (last == after + 3 && word(after + 1, "NO") && word(after + 2, "KEY") && word(last, "UPDATE")))
        keywordChoices = {"RETURNING", "WHERE"};
      else return false;
    } else return false;
    expect = Expect::FixedKeywords;
    return true;
  }
  bool postgresReturningGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        !options.language.postgresAtLeast(18) ||
        before.empty() || !qualifier.empty() || quotedPrefix || parameterPrefix) return false;
    std::size_t depth = 0;
    std::optional<std::size_t> returning;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    for (std::size_t i = 0; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) { --depth; continue; }
      if (!depth && word(i, "RETURNING")) returning = i;
    }
    if (!returning) return false;
    const std::size_t last = before.size() - 1, after = *returning + 1;
    if (last == *returning) {
      add("WITH", "WITH (OLD AS old_row, NEW AS new_row)", "rename the previous and current rows",
          CompletionKind::Keyword, 140, 13, 7);
      return false;
    }
    if (!word(after, "WITH")) return false;
    if (last == after) {
      add("(OLD AS …, NEW AS …)", "(OLD AS old_row, NEW AS new_row)", "return both row versions",
          CompletionKind::Snippet, 150, 8, 7);
      expect = Expect::FixedKeywords;
      return true;
    }
    if (!isSymbol(before[after + 1], "(") || !depth) return false;
    for (std::size_t i = after + 2; i <= last; ++i)
      if (isSymbol(before[i], ")")) return false;
    if (last == after + 1 || isSymbol(before.back(), ",")) {
      bool old = false, next = false;
      for (std::size_t i = after + 2; i < last; ++i) {
        old |= word(i, "OLD") && word(i + 1, "AS");
        next |= word(i, "NEW") && word(i + 1, "AS");
      }
      if (!old) keywordChoices.push_back("OLD AS");
      if (!next) keywordChoices.push_back("NEW AS");
    } else if ((last == after + 2 || isSymbol(before[last - 1], ",")) &&
               (word(last, "OLD") || word(last, "NEW"))) keywordChoices = {"AS"};
    expect = Expect::FixedKeywords;
    return true;
  }
  bool postgresIdentityOverrideGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        !options.language.postgresAtLeast(10) ||
        before.empty() || quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    std::size_t depth = 0;
    bool merge = false, insert = false;
    std::optional<std::size_t> overriding;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) { --depth; continue; }
      if (depth) continue;
      merge |= word(i, "MERGE");
      if (word(i, "INSERT")) { insert = true; overriding.reset(); }
      if (!insert) continue;
      if (word(i, "OVERRIDING")) overriding = i;
      if (word(i, "VALUES") || word(i, "SELECT") || word(i, "DEFAULT") || word(i, "RETURNING") || word(i, "WHEN")) {
        insert = false;
        overriding.reset();
      }
    }
    if (!insert || depth) return false;
    const auto last = before.size() - 1;
    if (!overriding && fold(prefix).rfind("OV", 0) == 0) {
      add("OVERRIDING", "OVERRIDING ", "identity value policy for INSERT", CompletionKind::Keyword, 145);
      return false;
    }
    if (!overriding) return false;
    if (last == *overriding) keywordChoices = {"SYSTEM VALUE", "USER VALUE"};
    else if (last == *overriding + 1 && (word(last, "SYSTEM") || word(last, "USER"))) keywordChoices = {"VALUE"};
    else if (last == *overriding + 2 && word(last, "VALUE"))
      keywordChoices = merge ? std::vector<std::string>{"VALUES"} : std::vector<std::string>{"VALUES", "SELECT", "WITH"};
    else return false;
    expect = Expect::FixedKeywords;
    return true;
  }
  bool postgresCteTraversalGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        !options.language.postgresAtLeast(14) || before.size() < 5 || parameterPrefix || !qualifier.empty()) return false;
    const auto size = before.size();
    const auto word = [&](std::size_t i, std::string_view value) { return i < size && wordAt(before, i, value); };
    const auto symbol = [&](std::size_t i, std::string_view value) { return i < size && isSymbol(before[i], value); };
    // Find the WITH at the cursor's depth. A view, INSERT or subquery can
    // precede it, and a finished sibling may contain its own recursive WITH.
    std::size_t start = size, nested = 0;
    for (auto k = size; k > 0;) {
      --k;
      if ((k & 63u) == 0) stop();
      if (symbol(k, ")")) { ++nested; continue; }
      if (symbol(k, "(")) {
        if (!nested) break;
        --nested;
        continue;
      }
      if (nested) continue;
      if (word(k, "WITH") && word(k + 1, "RECURSIVE")) { start = k; break; }
      if (word(k, "SELECT") || word(k, "INSERT") || word(k, "UPDATE") || word(k, "DELETE") ||
          word(k, "MERGE") || symbol(k, ";")) break;
    }
    if (start == size) return false;
    const auto offer = [&](std::vector<std::string> choices) {
      if (!quotedPrefix) keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto close = [&](std::size_t start) -> std::size_t {
      std::size_t depth = 0;
      for (auto i = start; i < size; ++i) {
        if ((i & 63u) == 0) stop();
        if (symbol(i, "(")) ++depth;
        else if (symbol(i, ")") && --depth == 0) return i + 1;
      }
      return size + 1;
    };
    const auto entryPoint = [&](std::size_t from) {
      const auto next = nextCompletionToken();
      return next == tokens.end() || !wordAt(tokens, std::size_t(next - tokens.begin()), from ? "CYCLE" : "SEARCH");
    };
    std::size_t i = start + 2;
    while (i < size) {
      stop();
      if (!ident(before[i])) return false;
      const auto name = canonical(before[i++]);
      if (symbol(i, "(")) i = close(i);
      if (!word(i++, "AS")) return false;
      if (word(i, "NOT")) ++i;
      if (word(i, "MATERIALIZED")) ++i;
      if (!symbol(i, "(")) return false;
      const auto bodyStart = i + 1;
      const auto bodyEnd = i = close(i);
      if (i > size) return false;
      if (symbol(i, ",")) { ++i; continue; }
      const auto traversalShape = [&]() -> std::shared_ptr<const TableDefinition> {
        // A matching column, schema-qualified table, or inner WITH shadow
        // doesn't make the UNION recursive. Ask the binder only at a
        // traversal completion site, never for each preceding sibling.
        bool unionQuery = false;
        for (auto k = bodyStart; k + 1 < bodyEnd; ++k) {
          if ((k & 63u) == 0) stop();
          if (word(k, "UNION")) { unionQuery = true; break; }
        }
        if (!unionQuery) return {};
        const auto begin = before[start].range.begin;
        const auto end = before[bodyEnd - 1].range.end;
        auto sql = source.substr(begin, end - begin) + " SELECT * FROM " + quote(name);
        const auto parsed = compile(dialect, std::move(sql), options.language, catalog, names);
        const auto &model = parsed->model;
        if (model.roots.empty()) return {};
        const auto &root = model.at(model.roots.front() - 1);
        if (root.ctes.empty()) return {};
        const auto &cte = root.ctes.back();
        if (cte.name != name || !cte.query || cte.query > model.queries.size()) return {};
        const auto &set = model.at(cte.query - 1).setOperation;
        if (!set || !set->recursive || !set->left || !set->right ||
            model.at(set->left - 1).setOperation || model.at(set->right - 1).setOperation) return {};
        return cte.definition;
      };
      if (i == size) {
        if (!quotedPrefix && entryPoint(0) && traversalShape()) {
          add("SEARCH", "SEARCH ", "递归查询的遍历顺序", CompletionKind::Keyword, 170);
          if (entryPoint(1))
            add("CYCLE", "CYCLE ", "检测递归查询中的重复键", CompletionKind::Keyword, 170);
        }
        return false;
      }
      const auto keyList = [&]() -> bool {
        std::set<std::string> used;
        while (true) {
          if (i == size) {
            const auto shape = traversalShape();
            if (!shape) { offer({}); return false; }
            for (const auto &column : shape->columns) {
              stop();
              if (!column.name.empty()) listColumns.push_back(column.name);
            }
            assignedColumns = std::move(used);
            columnListDetail = "递归查询的输出列";
            expect = Expect::ColumnList;
            return false;
          }
          if (!ident(before[i]) || word(i, "SET")) return false;
          used.insert(key(canonical(before[i++])));
          if (!symbol(i, ",")) break;
          ++i;
        }
        if (i == size) { offer({"SET"}); return false; }
        return word(i++, "SET");
      };
      if (word(i, "SEARCH")) {
        ++i;
        if (i == size) return offer({"DEPTH FIRST", "BREADTH FIRST"});
        if (!word(i, "DEPTH") && !word(i, "BREADTH")) return false;
        if (++i == size) return offer({"FIRST"});
        if (!word(i++, "FIRST")) return false;
        if (i == size) return offer({"BY"});
        if (!word(i++, "BY")) return false;
        if (!keyList()) return expect == Expect::FixedKeywords || expect == Expect::ColumnList;
        if (i == size) return offer({});
        if (!ident(before[i++])) return false;
        if (i == size) {
          if (!quotedPrefix && entryPoint(1) && traversalShape())
            add("CYCLE", "CYCLE ", "检测递归查询中的重复键", CompletionKind::Keyword, 170);
          return false;
        }
      }
      if (word(i, "CYCLE")) {
        ++i;
        if (!keyList()) return expect == Expect::FixedKeywords || expect == Expect::ColumnList;
        if (i == size) return offer({});
        if (!ident(before[i++])) return false;
        if (i == size) return offer({"TO", "USING"});
        if (word(i, "TO")) {
          const auto trailingConstant = [&](std::string_view terminator) {
            if (++i == size) { offer({"TRUE", "FALSE", "NULL"}); return false; }
            for (; i < size && !word(i, terminator); ++i) {
              if ((i & 63u) == 0) stop();
              if (word(i, "SELECT") || word(i, "INSERT") || word(i, "UPDATE") || word(i, "DELETE")) return false;
            }
            if (i == size) { offer({std::string(terminator)}); return false; }
            return true;
          };
          if (!trailingConstant("DEFAULT") || !trailingConstant("USING")) return expect == Expect::FixedKeywords;
        }
        if (!word(i++, "USING")) return false;
        if (i == size) return offer({});
        if (!ident(before[i++])) return false;
      }
      if (!symbol(i, ",")) return false;
      ++i;
    }
    return false;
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
  std::vector<std::string> hintedTableName(std::size_t end, StatementKind *site = nullptr) {
    const bool sqlite = dialect == Dialect::SQLite;
    const bool sqlServer = dialect == Dialect::SQLServer;
    while (!sqlite && !sqlServer && end && hintSymbol(end - 1, ")")) {
      const auto open = hintListOpening(end);
      if (!open) return {};
      const auto previous = mysqlIndexHintHeader(*open);
      if (!previous) break;
      end = *previous;
    }
    const auto relationStart = [&](std::size_t begin) {
      if (!begin) return false;
      auto previous = begin - 1;
      if (sqlServer && hintSymbol(previous, ")")) {
        const auto open = hintListOpening(previous + 1);
        if (!open || !*open || !hintWord(*open - 1, "TOP")) return false;
        previous = *open - 1;
        if (!previous) return false;
        --previous;
      }
      while (previous && (hintWord(previous, "LOW_PRIORITY") || hintWord(previous, "IGNORE") ||
          hintWord(previous, "ROLLBACK") || hintWord(previous, "ABORT") || hintWord(previous, "REPLACE") ||
          hintWord(previous, "FAIL") || hintWord(previous, "OR"))) --previous;
      if (hintWord(previous, "UPDATE")) { if (site) *site = StatementKind::Update; return true; }
      if (sqlServer && (hintWord(previous, "INSERT") || hintWord(previous, "DELETE") || hintWord(previous, "MERGE"))) {
        if (site) *site = hintWord(previous, "INSERT") ? StatementKind::Insert :
            hintWord(previous, "DELETE") ? StatementKind::Delete : StatementKind::Merge;
        return true;
      }
      if (hintWord(previous, "JOIN") || hintWord(previous, "STRAIGHT_JOIN") || (sqlServer && hintWord(previous, "APPLY")))
        return true;
      const bool into = sqlServer && hintWord(previous, "INTO");
      if (!into && !hintWord(previous, "FROM") && !hintWord(previous, "USING") && !hintSymbol(previous, ",")) return false;
      const bool afterFrom = hintWord(previous, "FROM");
      const bool usingDelete = hintWord(previous, "USING");
      const auto from = previous;
      while (previous) {
        --previous;
        if ((previous & 63u) == 0) stop();
        if (hintSymbol(previous, ")")) {
          const auto open = hintListOpening(previous + 1);
          if (!open) return false;
          if (const auto hint = mysqlIndexHintHeader(*open)) previous = *hint;
          else previous = *open;
          continue;
        }
        if (hintWord(previous, "SELECT")) return !usingDelete && !into;
        if (sqlServer && hintWord(previous, "INSERT")) {
          if (site && into) *site = StatementKind::Insert;
          return into;
        }
        if (sqlServer && hintWord(previous, "MERGE")) {
          if (site && into) *site = StatementKind::Merge;
          return into || usingDelete;
        }
        if (hintWord(previous, "UPDATE")) return !into && !usingDelete && (!afterFrom || sqlite || sqlServer);
        if (hintWord(previous, "DELETE")) {
          if (sqlServer && afterFrom && site) {
            auto target = previous + 1;
            if (hintWord(target, "TOP") && hintSymbol(target + 1, "(")) {
              target += 2;
              while (target < from && !hintSymbol(target, ")")) ++target;
              if (target < from) ++target;
            }
            if (target == from) *site = StatementKind::Delete;
          }
          if (sqlServer) return !into && !usingDelete;
          if (!afterFrom || supportsDeleteTargetIndexHints(dialect)) return true;
          auto target = previous + 1;
          while (target < from && (hintWord(target, "LOW_PRIORITY") || hintWord(target, "QUICK") ||
                 hintWord(target, "IGNORE"))) ++target;
          return target < from;
        }
        if (hintSymbol(previous, "(") || hintWord(previous, "SET") || hintWord(previous, "WHERE") ||
            hintWord(previous, "ORDER") || hintWord(previous, "GROUP") || hintWord(previous, "HAVING") ||
            hintWord(previous, "LIMIT") || hintWord(previous, "RETURNING")) return false;
      }
      return false;
    };
    const auto afterName = [&](std::size_t finish) -> std::vector<std::string> {
      if (!sqlite && !sqlServer && finish && hintSymbol(finish - 1, ")")) {
        const auto open = hintListOpening(finish);
        if (open && *open && hintWord(*open - 1, "PARTITION")) finish = *open - 1;
      }
      if (!finish || !ident(before[finish - 1])) return {};
      auto begin = finish - 1;
      while (begin >= 2 && hintSymbol(begin - 1, ".") && ident(before[begin - 2])) begin -= 2;
      if (!relationStart(begin)) return {};
      std::vector<std::string> result;
      for (auto i = begin; i < finish; i += 2) result.push_back(canonical(before[i]));
      return result;
    };
    auto name = afterName(end);
    if (name.empty() && end && ident(before[end - 1])) {
      static const std::set<std::string> nonAliasClauseKeywords{
          "WHERE", "JOIN", "INNER", "LEFT", "RIGHT", "FULL", "CROSS", "OUTER",
          "NATURAL", "STRAIGHT_JOIN", "APPLY", "ON", "USING", "GROUP", "ORDER",
          "HAVING", "LIMIT", "OFFSET", "FETCH", "UNION", "INTERSECT", "EXCEPT",
          "MINUS", "SET", "VALUES", "INTO", "RETURNING", "OUTPUT", "WINDOW",
          "QUALIFY", "PREWHERE", "FOR", "WITH", "WHEN", "THEN", "ELSE", "END",
          "AND", "OR", "NOT", "AS", "SELECT", "FROM", "OPTION", "TOP",
          "DISTINCT", "PIVOT", "UNPIVOT", "TABLESAMPLE", "CONNECT", "START",
          "PARTITION", "CLUSTER", "DISTRIBUTE", "SORT", "LATERAL", "INDEXED",
          "USE", "FORCE", "IGNORE"};
      const bool clauseKeyword = before[end - 1].kind == TokenKind::Word &&
          nonAliasClauseKeywords.count(fold(before[end - 1].value));
      if (end >= 2 && hintWord(end - 2, "AS"))
        name = afterName(end - 2);
      else if (!clauseKeyword)
        name = afterName(end - 1);
    }
    return name;
  }
  bool addTableIndexCompletions(const std::vector<std::string> &table,
                               const std::optional<std::size_t> &list,
                               const std::vector<std::string> &excluded = {}) {
    if (table.empty()) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!catalog) return true;
    if (cursorQuery && std::any_of(cursorQuery->tables.begin(), cursorQuery->tables.end(), [&](const auto &r) {
          return r.query && r.name == table;
        })) return true;
    auto candidates = catalog->listTableIndexes(names, table, options.maxCatalogEntries + 1);
    if (candidates.size() > options.maxCatalogEntries) {
      candidates.resize(options.maxCatalogEntries);
      result.truncated = true;
    }
    std::set<std::string> used;
    if (list)
      for (auto i = *list + 1; i < before.size(); ++i)
        if (ident(before[i])) used.insert(fold(before[i].value));
    for (const auto &name : candidates) {
      stop();
      if (!used.count(fold(name)) && !std::binary_search(excluded.begin(), excluded.end(), name))
        add(name, mysql(dialect) && !quotedPrefix && fold(name) == "PRIMARY" ? "PRIMARY" : spelling(name, quotedPrefix),
            "index on " + table.back(), CompletionKind::Index, 170);
    }
    return true;
  }
  bool finishHintKeywords(std::vector<std::string> words) {
    if (quotedPrefix) return false;
    keywordChoices = std::move(words);
    expect = Expect::FixedKeywords;
    return true;
  }
  bool sqlServerTableHintGrammar() {
    const auto size = before.size();
    using H = SqlServerTableHintKind;
    std::size_t depth = 0;
    for (auto i = size; i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      if (hintSymbol(i, ")")) { ++depth; continue; }
      if (!hintSymbol(i, "(")) continue;
      if (depth) { --depth; continue; }
      if (!i || !hintWord(i - 1, "WITH")) continue;
      auto site = StatementKind::Select;
      const auto table = hintedTableName(i - 1, &site);
      if (table.empty()) break;
      std::vector<H> prior;
      std::optional<H> active;
      std::size_t head = 0;
      for (std::size_t k = i + 1; k < size; ++k) {
        if ((k & 63u) == 0) stop();
        if (hintSymbol(k, "(")) ++depth;
        else if (hintSymbol(k, ")") && depth) --depth;
        else if (!depth && hintSymbol(k, ",")) active.reset();
        else if (!depth && before[k].kind == TokenKind::Word &&
                 !(active == H::Index && k == head + 2 && hintSymbol(head + 1, "="))) {
          if (const auto entry = sqlServerTableHintKind(fold(before[k].value))) {
            prior.push_back(*entry);
            active = entry;
            head = k;
          }
        }
      }
      if (active == H::Index && (depth == 1 || (head + 2 == size && hintSymbol(head + 1, "="))))
        return addTableIndexCompletions(table, openColumnList());
      if (active == H::ForceSeek && depth == 1 && head + 2 == size)
        return addTableIndexCompletions(table, {});
      if (active == H::ForceSeek && depth == 2) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        const auto list = openColumnList();
        if (!list || *list != head + 3 || !ident(before[head + 2]) || !catalog) return true;
        const auto index = canonical(before[head + 2]);
        const auto key = catalog->tableIndexKeys(names, table, index);
        std::size_t used = 0;
        for (auto k = *list + 1; k < size; k += 2, ++used)
          if (used >= key.size() || !catalog->columnNameEquals(key[used], canonical(before[k]))) return true;
        if (used < key.size())
          add(key[used], spelling(key[used], quotedPrefix), "next key of " + index, CompletionKind::Column, 170);
        return true;
      }
      if (depth || (active == H::SpatialWindowMaxCells && hintSymbol(size - 1, "=")))
        return finishHintKeywords({});
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (quotedPrefix) return true;
      const bool write = site == StatementKind::Insert || site == StatementKind::Update || site == StatementKind::Delete;
      for (std::size_t k = 0; k < static_cast<std::size_t>(H::KeepIdentity); ++k) {
        const auto kind = static_cast<H>(k);
        if (std::find(prior.begin(), prior.end(), kind) != prior.end() ||
            std::any_of(prior.begin(), prior.end(), [&](H earlier) { return sqlServerTableHintConflict(earlier, kind); }))
          continue;
        if ((write || site == StatementKind::Merge) && (kind == H::NoLock || kind == H::ReadUncommitted)) continue;
        if (write && (kind == H::Index || kind == H::ForceScan)) continue;
        if (site == StatementKind::Insert && (kind == H::ReadPast || kind == H::ReadCommittedLock)) continue;
        const std::string keyword(sqlServerTableHintName(kind));
        if (kind == H::Index) {
          const auto next = nextCompletionToken();
          const bool hasArguments = next != tokens.end() && (isSymbol(*next, "(") || isSymbol(*next, "="));
          add(keyword, hasArguments ? keyword : keyword + " ()", "select indexes for this source",
              CompletionKind::Keyword, 155, hasArguments ? keyword.size() : keyword.size() + 2);
        } else if (kind == H::SpatialWindowMaxCells)
          add(keyword, keyword + " = ", "spatial cells (1 to 8192)", CompletionKind::Keyword, 145);
        else
          add(keyword, keyword, "SQL Server table hint", CompletionKind::Keyword, 150);
      }
      return true;
    }
    if (quotedPrefix) return false;
    if (hintWord(size - 1, "WITH") && !hintedTableName(size - 1).empty()) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || !isSymbol(*next, "("))
        add("()", "()", "table hints", CompletionKind::Snippet, 145, 1);
      return finishHintKeywords({});
    }
    if (!hintedTableName(size).empty()) {
      const auto next = nextCompletionToken();
      const bool hasList = next != tokens.end() && isSymbol(*next, "(");
      add("WITH", hasList ? "WITH" : "WITH ()", "SQL Server table hints", CompletionKind::Keyword, 145, hasList ? 4 : 6);
    }
    return false;
  }
  bool tableIndexHintGrammar() {
    const bool sqlite = dialect == Dialect::SQLite;
    const bool sqlServer = dialect == Dialect::SQLServer;
    if ((!sqlite && !sqlServer && !supportsMySqlIndexHints(dialect, options.language.extension)) ||
        before.size() < 2 || parameterPrefix || !qualifier.empty()) return false;
    if (sqlServer && options.language.extension == SqlExtension::None &&
        (isSymbol(before.back(), "(") || isSymbol(before.back(), ","))) {
      const auto open = openingParenthesis(before.size());
      if (open && *open >= 2 && hintWord(*open - 1, "OPTION") &&
          !hintWord(*open - 2, "SELECT") && !hintWord(*open - 2, "WHERE") &&
          (before[*open - 2].kind != TokenKind::Symbol || hintSymbol(*open - 2, ")") ||
           hintSymbol(*open - 2, "*"))) {
        std::vector<std::string> choices;
        for (const auto &spec : sqlServerHintSpecs) {
          if (spec.kind == SqlServerQueryHintKind::UseHint && !options.language.sqlServerAtLeast(13)) continue;
          choices.emplace_back(spec.spelling);
        }
        return finishHintKeywords(std::move(choices));
      }
    }
    if (sqlServer) return sqlServerTableHintGrammar();
    const auto size = before.size();
    if (sqlite) {
      if (hintWord(size - 2, "INDEXED") && hintWord(size - 1, "BY"))
        return addTableIndexCompletions(hintedTableName(size - 2), {});
      if (hintWord(size - 1, "INDEXED") && !hintedTableName(size - 1).empty()) return finishHintKeywords({"BY"});
      if (hintWord(size - 1, "NOT") && !hintedTableName(size - 1).empty()) return finishHintKeywords({"INDEXED"});
      if (!quotedPrefix && !hintedTableName(size).empty()) {
        add("INDEXED BY", "INDEXED BY ", "require an index for this table", CompletionKind::Keyword, 145);
        add("NOT INDEXED", "NOT INDEXED", "exclude indexes for this table", CompletionKind::Keyword, 145);
      }
      return false;
    }
    if (const auto list = openColumnList())
      if (const auto start = mysqlIndexHintHeader(*list))
        return addTableIndexCompletions(hintedTableName(*start), list);
    if (quotedPrefix) return false;
    if (mysqlIndexHintMethod(size - 1) && !hintedTableName(size - 1).empty()) return finishHintKeywords({"INDEX", "KEY"});
    if (size >= 3 && hintWord(size - 1, "FOR") && mysqlIndexHintWord(size - 2) && mysqlIndexHintMethod(size - 3) &&
        !hintedTableName(size - 3).empty()) return finishHintKeywords({"JOIN", "ORDER BY", "GROUP BY"});
    if (size >= 4 && mysqlIndexHintScoped(size - 1) && hintWord(size - 2, "FOR") && mysqlIndexHintWord(size - 3) &&
        mysqlIndexHintMethod(size - 4) && !hintedTableName(size - 4).empty()) return finishHintKeywords({"BY"});
    if (const auto start = mysqlIndexHintHeader(size); start && !hintedTableName(*start).empty()) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || !isSymbol(*next, "("))
        add("()", "()", "index list", CompletionKind::Snippet, 145, 1);
      return size - *start == 2 ? finishHintKeywords({"FOR JOIN", "FOR ORDER BY", "FOR GROUP BY"}) : finishHintKeywords({});
    }
    if (!hintedTableName(size).empty())
      for (const auto *clause : {"USE INDEX", "FORCE INDEX", "IGNORE INDEX"})
        add(clause, std::string(clause) + " ", "choose indexes for this table", CompletionKind::Keyword, 145);
    return false;
  }
  bool sqliteMaintenanceGrammar() {
    if (dialect != Dialect::SQLite || before.empty() || parameterPrefix) return false;
    const bool vacuum = hintWord(0, "VACUUM");
    const bool analyze = hintWord(0, "ANALYZE");
    if (!vacuum && !analyze && !hintWord(0, "REINDEX")) return false;
    const auto size = before.size();
    if (vacuum) {
      if ((size >= 2 && hintWord(1, "INTO")) || (size >= 3 && hintWord(2, "INTO"))) {
        if (!hintWord(size - 1, "INTO")) return false;
        if (!quotedPrefix && options.snippets)
          add("'backup.sqlite'", "'backup.sqlite'", "destination filename expression", CompletionKind::Snippet, 150, 1, 13);
        expect = Expect::Expression;
        return true;
      }
      if (!qualifier.empty()) { expect = Expect::FixedKeywords; return true; }
      if (size == 1) {
        for (const auto *schema : {"main", "temp"})
          add(schema, spelling(schema, quotedPrefix), "SQLite schema", CompletionKind::Schema, 140);
        if (!quotedPrefix) keywordChoices = {"INTO"};
        expect = Expect::FixedKeywords;
        return true;
      }
      if (size == 2 && (ident(before[1]) || before[1].kind == TokenKind::String))
        return finishHintKeywords({"INTO"});
      expect = Expect::FixedKeywords;
      return true;
    }
    if (size == 1 || (size == 3 && qualifier.size() == 1 && hintSymbol(2, "."))) {
      if (qualifier.empty()) {
        for (const auto *schema : {"main", "temp"})
          add(schema, spelling(schema, quotedPrefix) + (analyze ? "" : qualifierSuffix()),
              "SQLite schema", CompletionKind::Schema, 140);
        if (!analyze && !quotedPrefix) {
          for (const auto *collation : {"BINARY", "NOCASE", "RTRIM"})
            add(collation, collation, "SQLite collation", CompletionKind::Keyword, 135);
          add("EXPRESSIONS", "EXPRESSIONS", "rebuild expression indexes (SQLite 3.53+)", CompletionKind::Keyword, 130);
        }
      }
      expect = Expect::Relation;
      objects(CatalogObjectKind::Index);
      return true;
    }
    expect = Expect::FixedKeywords;
    return true;
  }
  bool mysqlPartitionGrammar() {
    if (dialect != Dialect::MySQL || options.language.extension != SqlExtension::None || before.size() < 2 ||
        parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    if (!word(0, "CREATE") || !word(1, "TABLE")) {
      if (quotedPrefix || (!word(0, "SELECT") && !word(0, "DELETE") && !word(0, "UPDATE") &&
          !word(0, "INSERT") && !word(0, "REPLACE") && !word(0, "WITH"))) return false;
      auto table = before.size() - 1;
      if (!ident(before[table])) return false;
      while (table >= 2 && isSymbol(before[table - 1], ".") && ident(before[table - 2])) table -= 2;
      if (table && (word(table - 1, "FROM") || word(table - 1, "JOIN") || word(table - 1, "UPDATE") ||
          ((word(0, "INSERT") || word(0, "REPLACE")) && word(table - 1, "INTO")))) {
        const bool alreadyOpen = openingParenthesisFollows();
        add("PARTITION", alreadyOpen ? "PARTITION" : "PARTITION ()", "select partitions of this table",
            CompletionKind::Keyword, 145, alreadyOpen ? 9 : 11);
      }
      return false;
    }
    if (before.size() < 5) return false;
    const auto offer = [&](std::vector<std::string> choices) {
      if (quotedPrefix) return false;
      const auto typed = fold(prefix);
      if (!typed.empty() && std::none_of(choices.begin(), choices.end(), [&](const auto &choice) {
            return choice.rfind(typed, 0) == 0;
          })) return false;
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    std::size_t depth = 0, bodyEnd = 0, clause = before.size();
    for (std::size_t i = 2; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) {
        if (!--depth && !bodyEnd) bodyEnd = i;
      } else if (!depth && bodyEnd && word(i, "PARTITION")) { clause = i; break; }
      else if (!depth && (word(i, "AS") || word(i, "SELECT"))) return false;
    }
    const auto last = before.size() - 1;
    if (!bodyEnd) return false;
    if (clause == before.size()) return last == bodyEnd && !prefix.empty() && offer({"PARTITION BY"});
    if (last == clause) return offer({"BY"});
    if (!word(clause + 1, "BY")) return false;
    if (last == clause + 1) return offer({"RANGE", "LIST", "HASH", "KEY", "LINEAR"});
    auto method = clause + 2;
    if (word(method, "LINEAR") && last == method) return offer({"HASH", "KEY"});
    if (word(method, "LINEAR")) ++method;
    const bool range = word(method, "RANGE"), list = word(method, "LIST");
    const bool columnsMode = word(method + 1, "COLUMNS"), key = word(method, "KEY");
    if (last == method && (range || list)) return offer({"COLUMNS"});
    const auto nextOpen = [&](std::size_t index) {
      for (; index < before.size() && !isSymbol(before[index], "("); ++index)
        if ((index & 63u) == 0) stop();
      return index;
    };
    const auto afterKey = [&](std::size_t open) {
      depth = 1;
      auto close = open + 1;
      for (; close < before.size() && depth; ++close) {
        if ((close & 63u) == 0) stop();
        if (isSymbol(before[close], "(")) ++depth;
        if (isSymbol(before[close], ")")) --depth;
      }
      return close;
    };
    const auto keyCompletions = [&](std::size_t opening, bool fieldsOnly) {
      const auto endpoint = before[clause].range.begin;
      const auto declaration = compile(dialect, source.substr(base, endpoint - base), options.language, catalog, names);
      if (!declaration->syntaxValid || declaration->model.roots.size() != 1) return false;
      const auto &table = declaration->model.queries.at(declaration->model.roots.front() - 1);
      if (!table.ddl || table.ddl->object != ObjectKind::Table) return false;
      for (const auto &column : table.ddl->definitions) listColumns.push_back(column.name);
      if (fieldsOnly) excludeEarlierListColumns(opening);
      else if (!quotedPrefix) {
        const bool alreadyOpen = openingParenthesisFollows();
        for (const std::string function : {"YEAR", "TO_DAYS", "TO_SECONDS", "UNIX_TIMESTAMP", "MOD"})
          add(function, alreadyOpen ? function : function + "()", "partition key function", CompletionKind::Function,
              110, function.size() + (alreadyOpen ? 0 : 1));
      }
      columnListDetail = "column declared in this table";
      expect = Expect::ColumnList;
      return true;
    };
    const auto opening = nextOpen(method + 1);
    if (opening == before.size()) return false;
    const auto close = afterKey(opening);
    if (depth) return keyCompletions(opening, columnsMode || key);
    if (close == before.size())
      return offer((range || list) ? std::vector<std::string>{"PARTITIONS", "SUBPARTITION BY"}
                                   : std::vector<std::string>{"PARTITIONS"});
    const auto tail = word(close, "PARTITIONS") && close + 1 < before.size() &&
        before[close + 1].kind == TokenKind::Number ? close + 2 : close;
    if ((range || list) && tail == before.size()) return offer({"SUBPARTITION BY"});
    bool subpartition = false;
    auto definition = tail;
    if ((range || list) && word(tail, "SUBPARTITION")) {
      subpartition = true;
      if (last == tail) return offer({"BY"});
      if (!word(tail + 1, "BY")) return false;
      auto subMethod = tail + 2;
      if (last == tail + 1) return offer({"HASH", "KEY", "LINEAR"});
      if (word(subMethod, "LINEAR")) {
        if (last == subMethod) return offer({"HASH", "KEY"});
        ++subMethod;
      }
      const auto subOpening = nextOpen(subMethod + 1);
      if (subOpening == before.size()) return false;
      definition = afterKey(subOpening);
      if (depth) return keyCompletions(subOpening, word(subMethod, "KEY"));
      if (definition == before.size()) return offer({"SUBPARTITIONS"});
    }
    definition = nextOpen(definition);
    if (definition == before.size()) return false;
    depth = 1;
    std::optional<std::size_t> part, subDefinition;
    for (std::size_t i = definition + 1; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) {
        if (subpartition && depth == 1 && part && i > *part + 1 &&
            !word(i - 1, "THAN") && !word(i - 1, "IN"))
          subDefinition = i;
        ++depth;
      } else if (isSymbol(before[i], ")") && depth) {
        if (--depth == 1) subDefinition.reset();
      } else if (depth == 1 && word(i, "PARTITION")) {
        part = i;
      }
    }
    if (depth == 1 && (!part || isSymbol(before.back(), ","))) return offer({"PARTITION"});
    if (depth == 2 && subDefinition && (last == *subDefinition || isSymbol(before.back(), ",")))
      return offer({"SUBPARTITION"});
    if (!part) return false;
    if (last == *part + 1 && (range || list)) return offer({range ? "VALUES LESS THAN" : "VALUES IN"});
    if (last == *part + 2 && word(last, "VALUES") && (range || list)) return offer({range ? "LESS THAN" : "IN"});
    if (range && word(last, "LESS")) return offer({"THAN"});
    if (range && ((word(last, "THAN") && !columnsMode) ||
        (depth == 2 && (isSymbol(before.back(), "(") || isSymbol(before.back(), ",")))))
      return offer({"MAXVALUE"});
    return false;
  }
  bool indexColumnGrammar() {
    if (before.size()<2 || parameterPrefix || !qualifier.empty()) return false;
    const auto symbol=[&](std::size_t i,std::string_view spelling) {
      return before[i].kind==TokenKind::Symbol && before[i].value==spelling;
    };
    const auto word=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==spelling;
    };
    if (!word(0,"CREATE")) return false;
    const bool inlineTable=mysql(dialect) && (word(1,"TABLE") ||
        (word(1,"TEMPORARY") && word(2,"TABLE")));
    const auto last=before.size()-1;
    const bool special = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex);
    const auto specialWord = [&](std::size_t i) { return word(i, "FULLTEXT") || word(i, "SPATIAL"); };
    if (special && !quotedPrefix && specialWord(last) &&
        ((inlineTable && openColumnList()) || last == 1)) {
      keywordChoices = inlineTable ? std::vector<std::string>{"INDEX", "KEY"} : std::vector<std::string>{"INDEX"};
      expect = Expect::FixedKeywords;
      return true;
    }
    const bool cockroach = options.language.extension == SqlExtension::CockroachDb;
    const bool specializedIndex = cockroach && (word(1, "INVERTED") || word(1, "VECTOR"));
    if (specializedIndex && last == 1 && !quotedPrefix) {
      keywordChoices = {"INDEX"};
      expect = Expect::FixedKeywords;
      return true;
    }
    const bool standalone=word(1,"INDEX") ||
        ((word(1,"UNIQUE") || specializedIndex || (special && specialWord(1))) && word(2,"INDEX"));
    if (!inlineTable && !standalone) return false;
    if (standalone && special && word(1,"FULLTEXT") && !quotedPrefix && !openColumnList()) {
      if (word(last,"WITH") && last && symbol(last-1,")")) {
        keywordChoices = {"PARSER"};
        expect = Expect::FixedKeywords;
        return true;
      }
      if (symbol(last,")")) add("WITH PARSER", "WITH PARSER ", "name a full-text parser plugin", CompletionKind::Keyword, 145);
    }
    const bool yugabyte = options.language.extension == SqlExtension::YugabyteDb;
    if (standalone && yugabyte && word(last, "INDEX") && !quotedPrefix &&
        !prefix.empty() && std::string_view("NONCONCURRENTLY").substr(0, prefix.size()) == fold(prefix)) {
      keywordChoices = {"NONCONCURRENTLY"};
      expect = Expect::FixedKeywords;
      return true;
    }
    if (before.size()<6) return false;
    const bool includeAvailable=dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer;
    const auto splitAvailable = [](const ModelDdl &ddl) {
      return ddl.object == ObjectKind::Index &&
          !ddl.predicate && !ddl.tabletCount && ddl.yugabyteSplitPoints.empty() &&
          (ddl.indexMethod.empty() || ddl.indexMethod.back() == "lsm" ||
           ddl.indexMethod.back() == "btree");
    };
    if (standalone && yugabyte && !quotedPrefix) {
      const bool afterSplit = word(last, "SPLIT");
      const bool afterAt = last >= 1 && word(last, "AT") && word(last - 1, "SPLIT");
      const bool afterCount = last >= 2 && before[last].kind == TokenKind::Number &&
                             word(last - 1, "INTO") && word(last - 2, "SPLIT");
      if ((afterSplit || afterAt || afterCount) && !openColumnList()) {
        const auto split = afterSplit ? last : afterAt ? last - 1 : last - 2;
        const auto parsed = compile(dialect, source.substr(base, before[split].range.begin - base),
                                    options.language, catalog, names);
        if (parsed->syntaxValid && parsed->model.roots.size() == 1) {
          const auto &statement = parsed->model.at(parsed->model.roots.front() - 1);
          if (statement.ddl && splitAvailable(*statement.ddl)) {
            const bool range = statement.ddl->yugabyteIndexHasRangePrefix();
            if (afterSplit || (afterAt && range) || (afterCount && !range)) {
              keywordChoices = {afterSplit ? (range ? "AT VALUES" : "INTO") : afterAt ? "VALUES" : "TABLETS"};
              expect = Expect::FixedKeywords;
              return true;
            }
          }
        }
      }
      const auto typedKeyword = fold(prefix);
      if (!typedKeyword.empty() && std::string_view("HASH").substr(0, typedKeyword.size()) == typedKeyword &&
          openColumnList() && (ident(before[last]) || symbol(last, ")"))) {
        auto partial = source.substr(base, before[last].range.end - base);
        partial += ")";
        const auto parsed = compile(dialect, std::move(partial), options.language, catalog, names);
        if (parsed->syntaxValid && parsed->model.roots.size() == 1) {
          const auto &statement = parsed->model.at(parsed->model.roots.front() - 1);
          if (statement.ddl && splitAvailable(*statement.ddl) && !statement.ddl->keys.empty() &&
              (statement.ddl->keys.front().yugabyteHashGroupSize == statement.ddl->keys.size() ||
               (statement.ddl->keys.size() == 1 &&
                statement.ddl->keys.front().yugabyteOrder == YugabyteIndexOrder::Implicit))) {
            keywordChoices = {"HASH"};
            expect = Expect::FixedKeywords;
            return true;
          }
        }
      }
      const auto point = openColumnList();
      if (point && *point >= 4 && (symbol(last, "(") || symbol(last, ","))) {
        const auto split = openingParenthesis(*point);
        if (split && *split >= 3 && word(*split - 3, "SPLIT") &&
            word(*split - 2, "AT") && word(*split - 1, "VALUES")) {
          keywordChoices = {"MINVALUE", "MAXVALUE"};
          expect = Expect::FixedKeywords;
          punctuationCompletion = true;
          return true;
        }
      }
    }
    auto tail = last;
    bool nulls = false, nullsNot = false;
    if (dialect == Dialect::PostgreSQL && !cockroach && options.language.postgresAtLeast(15)) {
      nulls = word(last, "NULLS");
      nullsNot = last > 0 && word(last, "NOT") && word(last - 1, "NULLS");
      if (nulls) --tail;
      if (nullsNot) tail -= 2;
    }
    const bool afterHash = cockroach && word(tail, "HASH") && tail && word(tail - 1, "USING");
    const bool legacyBuckets = cockroach && before[tail].kind == TokenKind::Number && tail >= 3 &&
        symbol(tail - 1, "=") && word(tail - 2, "BUCKET_COUNT") && word(tail - 3, "WITH");
    if (standalone && includeAvailable && !quotedPrefix && (symbol(tail,")") || afterHash || legacyBuckets)) {
      const auto parsedIndex=compile(dialect,source.substr(base,before[tail].range.end-base),
                                     options.language,catalog,names);
      if (!parsedIndex->syntaxValid || parsedIndex->model.roots.size()!=1) return false;
      const auto &statement=parsedIndex->model.at(parsedIndex->model.roots.front()-1);
      if (!statement.ddl || statement.ddl->object!=ObjectKind::Index || statement.ddl->predicate)
        return false;
      keywordChoices = {"WHERE"};
      const auto &ddl = *statement.ddl;
      if (options.language.extension == SqlExtension::SpannerPostgres && !ddl.spannerIndexInterleave)
        keywordChoices.emplace_back("INTERLEAVE IN");
      if (yugabyte && splitAvailable(ddl))
        keywordChoices.push_back(ddl.yugabyteIndexHasRangePrefix() ? "SPLIT AT VALUES" : "SPLIT INTO");
      if (nulls || nullsNot) {
        if (ddl.postgresIndexNullsDistinct || !ddl.postgresIndexStorage.empty() || !ddl.tablespace.empty())
          return false;
        keywordChoices = nullsNot ? std::vector<std::string>{"DISTINCT"} :
                                   std::vector<std::string>{"DISTINCT", "NOT DISTINCT"};
        expect = Expect::FixedKeywords;
        return true;
      }
      if (cockroach) {
        const auto &index = ddl.cockroachIndex;
        const bool storage = !ddl.postgresIndexStorage.empty() || (index &&
            ((!index->legacyBucketCount && index->bucketCount) || !index->shardColumns.empty()));
        if (!storage) {
          if (ddl.includeColumns.empty() && cockroachIndexKind(ddl) == CockroachIndexPrefix::Ordinary) {
            if (!index || !index->hashSharded) keywordChoices.emplace_back("USING HASH");
            keywordChoices.insert(keywordChoices.begin(), {"STORING", "COVERING", "INCLUDE"});
          }
          keywordChoices.emplace_back("WITH");
        }
        keywordChoices.insert(keywordChoices.end(), {"VISIBLE", "NOT VISIBLE", "INVISIBLE", "VISIBILITY"});
      } else if (dialect == Dialect::PostgreSQL) {
        if (ddl.tablespace.empty()) {
          keywordChoices.insert(keywordChoices.begin(), "TABLESPACE");
          if (ddl.postgresIndexStorage.empty()) {
            keywordChoices.insert(keywordChoices.begin(), "WITH");
            if (options.language.postgresAtLeast(15) && !ddl.postgresIndexNullsDistinct) {
              if (ddl.unique) keywordChoices.insert(keywordChoices.begin(), "NULLS NOT DISTINCT");
              keywordChoices.insert(keywordChoices.begin(), "NULLS DISTINCT");
            }
          }
        }
        if (options.language.postgresAtLeast(11) && ddl.includeColumns.empty() &&
            !ddl.postgresIndexNullsDistinct && ddl.postgresIndexStorage.empty() && ddl.tablespace.empty())
          keywordChoices.insert(keywordChoices.begin(), "INCLUDE");
      } else if (ddl.includeColumns.empty()) keywordChoices.insert(keywordChoices.begin(), "INCLUDE");
      expect=Expect::FixedKeywords;
      return true;
    }
    if (!symbol(last,"(") && !symbol(last,",")) return false;
    const auto opening=openColumnList();
    if (!opening || *opening<4) return false;
    auto head=*opening;
    const bool hashGroup = standalone && yugabyte && symbol(head - 1, "(");
    if (hashGroup) --head;
    const bool includeList = standalone && includeAvailable && (word(head-1,"INCLUDE") ||
        (cockroach && (word(head-1,"STORING") || word(head-1,"COVERING"))));
    if (inlineTable) {
      if (head>=3 && word(head-2,"USING") && (word(head-1,"BTREE") || word(head-1,"HASH")))
        head-=2;
      const auto indexWord=[&](std::size_t i) { return word(i,"KEY") || word(i,"INDEX"); };
      if (head>=2 && (indexWord(head-1) || (special && specialWord(head - 1)))) --head;
      else if (head>=3 && indexWord(head-2) && ident(before[head-1])) head-=2;
      else if (head>=3 && special && specialWord(head-2) && ident(before[head-1])) head-=2;
      else return false;
      if (head && (word(head-1,"UNIQUE") || (special && specialWord(head - 1)))) --head;
      if (!head || (!symbol(head-1,",") && !symbol(head-1,"("))) return false;
    }
    std::size_t listDepth=0;
    for (std::size_t i=0;i<head;++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++listDepth;
      else if (symbol(i,")")) {
        if (!listDepth) return false;
        --listDepth;
      }
    }
    if (listDepth!=(inlineTable?1u:0u)) return false;

    const auto expectedObject=inlineTable?ObjectKind::Table:ObjectKind::Index;
    const auto fromDefinition=[&](const ModelStatement &table) {
      if (table.kind!=StatementKind::Create || !table.ddl || table.ddl->object!=expectedObject) return;
      if (!table.tables.empty() && table.tables.front().definition) {
        for (const auto &column : table.tables.front().definition->columns)
          appendCatalogColumn(column);
      } else if (inlineTable)
        for (const auto &column:table.ddl->definitions) listColumns.push_back(column.name);
      if (includeList) {
        if (cockroach && !table.tables.empty() && table.tables.front().definition &&
            table.tables.front().definition->primaryKeyKnown)
          for (const auto &column : table.tables.front().definition->primaryKey)
            assignedColumns.insert(key(column));
        for (const auto &part:table.ddl->keys) {
          if (!part.expression || part.expression>=table.expressions.size()) continue;
          const auto &expression=table.expressions[part.expression];
          if (expression.kind==ExprKind::Name && expression.name.size()==1)
            assignedColumns.insert(key(expression.name.front()));
        }
        for (const auto &column:table.ddl->includeColumns)
          assignedColumns.insert(key(column));
      }
    };
    if (cursorQuery) fromDefinition(*cursorQuery);
    if (listColumns.empty() && (!inlineTable || symbol(head-1,","))) {
      const auto *snapshot=declarations?static_cast<const CatalogSnapshot *>(declarations.get()):catalog;
      const auto end=inlineTable?before[head-1].range.begin:before[head].range.end;
      auto partial=source.substr(base,end-base);
      partial+=inlineTable?")":"__nvd_index_column__)";
      const auto definition=compile(dialect,std::move(partial),options.language,snapshot,names);
      if (!inlineTable && !definition->syntaxValid) return false;
      if (definition->syntaxValid && !definition->model.roots.empty())
        fromDefinition(definition->model.at(definition->model.roots.front()-1));
    }

    excludeEarlierListColumns(*opening);
    indexExpressionList = standalone && !includeList &&
                          (dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite);
    expect=Expect::ColumnList;
    return true;
  }
  bool constraintColumnGrammar() {
    if (before.size() < 6 || parameterPrefix || !qualifier.empty()) return false;
    const bool columnSlot = isSymbol(before.back(), "(") || isSymbol(before.back(), ",") || nameSite.postgresPeriodColumn;
    const bool yugabyte = options.language.extension == SqlExtension::YugabyteDb;
    if (!columnSlot && !yugabyte) return false;
    const auto word=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==spelling;
    };
    const auto symbol=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Symbol && before[i].value==spelling;
    };
    if (!word(0,"CREATE")) return false;
    std::size_t at=1;
    while (word(at,"TEMP") || word(at,"TEMPORARY") || word(at,"UNLOGGED") || word(at,"GLOBAL")) ++at;
    if (!word(at++,"TABLE")) return false;
    if (word(at,"IF") && word(at+1,"NOT") && word(at+2,"EXISTS")) at+=3;
    if (at>=before.size() || !ident(before[at++])) return false;
    while (symbol(at,".")) {
      ++at;
      if (at>=before.size() || !ident(before[at++])) return false;
    }
    if (!symbol(at,"(")) return false;
    auto list = openColumnList();
    if (!list || *list <= at + 1) return false;
    const bool hashList = yugabyte && symbol(*list - 1, "(") &&
        *list >= 3 && word(*list - 2, "KEY") && word(*list - 3, "PRIMARY");
    if (hashList) --*list;
    auto head=*list-1;
    if (word(head,"KEY")) {
      --head;
      if (!word(head,"PRIMARY") && !word(head,"FOREIGN") &&
          !(mysql(dialect) && word(head,"UNIQUE"))) return false;
    } else if (!word(head,"UNIQUE")) return false;

    std::size_t item=at+1,depth=1;
    for (auto i=item;i<head;++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++depth;
      else if (symbol(i,")")) {
        if (depth==1) return false;
        --depth;
      } else if (depth==1 && symbol(i,",")) item=i+1;
    }
    if (depth!=1 || (item!=head && !(item+2==head && word(item,"CONSTRAINT") && ident(before[item+1]))))
      return false;

    const bool yugabyteKey = yugabyte && word(head, "PRIMARY");
    if (!columnSlot) {
      if (!yugabyteKey || hashList || quotedPrefix) return false;
      const auto last = before.size() - 1;
      if (symbol(last, ")") && symbol(*list + 1, "(")) keywordChoices = {"HASH"};
      else if (word(last, "NULLS")) keywordChoices = {"FIRST", "LAST"};
      else if (word(last, "ASC") || word(last, "DESC"))
        keywordChoices = {"NULLS FIRST", "NULLS LAST"};
      else if (ident(before[last]) && (symbol(last - 1, "(") || symbol(last - 1, ","))) {
        keywordChoices = {"ASC", "DESC", "NULLS FIRST", "NULLS LAST"};
        if (last == *list + 1) keywordChoices.push_back("HASH");
      } else return false;
      expect = Expect::FixedKeywords;
      return true;
    }

    const auto readColumns=[&](const ModelStatement &statement) {
      if (!statement.ddl || statement.kind!=StatementKind::Create || statement.ddl->object!=ObjectKind::Table)
        return;
      for (const auto &column:statement.ddl->definitions)
        if (!nameSite.postgresPeriodColumn || possiblePostgresPeriodType(resolveDeclaredType(column.type, dialect).type))
          listColumns.push_back(column.name);
    };
    if (cursorQuery) readColumns(*cursorQuery);
    if (listColumns.empty() && item>at+1) {
      const auto end=before[item-1].range.begin;
      const auto prefix=compile(dialect,source.substr(base,end-base)+")",options.language,catalog,names);
      if (prefix->syntaxValid && prefix->model.roots.size()==1)
        readColumns(prefix->model.at(prefix->model.roots.front()-1));
    }
    if (yugabyteKey) {
      for (auto i = *list + 1; i < before.size(); ++i) {
        if ((i & 63u) == 0) stop();
        if (ident(before[i]) && (symbol(i - 1, "(") || symbol(i - 1, ",")))
          assignedColumns.insert(key(canonical(before[i])));
      }
    } else {
      excludeEarlierListColumns(*list);
    }
    auto next=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t offset) { return token.range.begin<offset; });
    const auto skipComments=[&] {
      while (next!=tokens.end() && next->kind==TokenKind::Comment) ++next;
    };
    skipComments();
    while (next!=tokens.end() && next->kind==TokenKind::Symbol && next->value==",") {
      stop();
      ++next;
      skipComments();
      if (next==tokens.end() || !ident(*next)) break;
      assignedColumns.insert(key(canonical(*next++)));
      skipComments();
    }
    columnListDetail="column declared in this table";
    expect=Expect::ColumnList;
    return true;
  }
  bool sqlServerVariableAt(std::size_t at) const {
    return dialect == Dialect::SQLServer && at < before.size() &&
           before[at].kind == TokenKind::Parameter && !before[at].value.empty() &&
           before[at].value.front() == '@';
  }
  bool generatedValueSlot(const std::vector<std::string> &target, const std::string &name,
                          std::optional<std::size_t> ordinal = {}) {
    if (quotedPrefix || !qualifier.empty() || !catalog || (!ordinal && name.empty())) return false;
    const auto table = catalog->findTable(names, target);
    if (!table || (ordinal && (!table->complete || !table->arityKnown))) return false;
    const auto wanted = key(name);
    std::size_t index = 0;
    ColumnBudget budget(*this);
    for (const auto &column : table->columns) {
      if (!budget.visit()) return false;
      if (ordinal) {
        if (column.hidden || index++ != *ordinal) continue;
      } else if (key(column.name) != wanted) continue;
      if (column.mysqlGenerated == MySqlGeneratedStorage::Ordinary) return false;
      add("DEFAULT", "DEFAULT", "生成列 · " + column.name, CompletionKind::Keyword, 170);
      if (dialect == Dialect::MariaDB)
        add("NULL", "NULL", "生成列 · " + column.name, CompletionKind::Keyword, 140);
      punctuationCompletion = true;
      expect = Expect::FixedKeywords;
      return true;
    }
    return false;
  }

  // Only at the start of a top-level tuple element. Commas in calls,
  // subqueries and string literals must not advance the target column.
  bool mysqlValuesSlot(const std::vector<std::string> &target, std::size_t at) {
    if (before.empty() || (!isSymbol(before.back(), "(") && !isSymbol(before.back(), ","))) return false;
    std::vector<std::string> fields;
    if (at < before.size() && isSymbol(before[at], "(")) {
      ++at;
      while (at < before.size()) {
        if ((at & 127u) == 0) stop();
        if (!ident(before[at])) return false;
        if (fields.size() >= options.language.limits.inferredColumns) return false;
        fields.push_back(canonical(before[at++]));
        if (at == before.size() || !isSymbol(before[at], ",")) break;
        ++at;
      }
      if (at == before.size() || !isSymbol(before[at++], ")")) return false;
    }
    if (!wordAt(before, at, "VALUE") && !wordAt(before, at, "VALUES")) return false;
    ++at;
    const bool row = wordAt(before, at, "ROW");
    while (at < before.size()) {
      if (row) {
        if (!wordAt(before, at, "ROW")) return false;
        ++at;
      }
      if (at == before.size() || !isSymbol(before[at++], "(")) return false;
      std::size_t depth = 1, slot = 0;
      for (; at < before.size() && depth; ++at) {
        stop();
        if (isSymbol(before[at], "(")) ++depth;
        else if (isSymbol(before[at], ")")) --depth;
        else if (depth == 1 && isSymbol(before[at], ",")) ++slot;
      }
      if (depth == 1) {
        if (fields.empty()) return generatedValueSlot(target, {}, slot);
        return slot < fields.size() && generatedValueSlot(target, fields[slot]);
      }
      if (depth || at == before.size() || !isSymbol(before[at++], ",")) return false;
    }
    return false;
  }
  bool writeColumnGrammar() {
    if (before.size() < 3 || parameterPrefix) return false;
    if (nameSite.kind == NameCompletionKind::UpdateAssignmentTarget && mysql(dialect) && cursorQuery &&
        cursorQuery->kind == StatementKind::Update && cursorQuery->tables.size() > 1) {
      // Assignment names may occur on both sides of a join. Suppress only
      // the actual bound target and retain both sources for ambiguity checks.
      for (const auto &assignment : cursorQuery->assignments) {
        stop();
        for (const auto id : assignment.targets) {
          const auto &field = cursorQuery->expressions.at(id);
          if (!field.binding || field.binding->scope != cursorQuery->id ||
              field.binding->table >= cursorQuery->tables.size() || field.name.empty()) continue;
          const auto &source = cursorQuery->tables[field.binding->table];
          assignedJoinColumns.emplace(source.sourceNameOrigin.begin, key(field.name.back()));
        }
      }
      expect = Expect::JoinedUpdateColumn;
      return true;
    }
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && before[i].kind == TokenKind::Word &&
             fold(before[i].value) == spelling;
    };
    const auto symbol = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && before[i].kind == TokenKind::Symbol &&
             before[i].value == spelling;
    };
    const bool upsert = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachUpsert);
    const auto insertWord = [&](std::size_t i) { return word(i, "INSERT") || (upsert && word(i, "UPSERT")); };
    std::size_t statement = 0, depth = 0;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if (symbol(i, "(")) ++depth;
      else if (symbol(i, ")") && depth) --depth;
      else if (symbol(i, ";") && !depth) statement = i + 1;
    }
    if (word(statement, "WITH")) {
      depth = 0;
      for (++statement; statement < before.size(); ++statement) {
        if (symbol(statement, "(")) ++depth;
        else if (symbol(statement, ")") && depth) --depth;
        else if (!depth && (insertWord(statement) || word(statement, "UPDATE"))) break;
      }
    }
    const bool insert = insertWord(statement) || (mysql(dialect) && word(statement, "REPLACE"));
    const bool update = word(statement, "UPDATE");
    if (!insert && !update) return false;
    std::size_t at = statement + 1;
    if (mysql(dialect)) {
      while (word(at, "LOW_PRIORITY") || word(at, "HIGH_PRIORITY") ||
             word(at, "DELAYED") || word(at, "IGNORE")) ++at;
    }
    if (insert && word(at, "INTO")) ++at;
    if (dialect == Dialect::PostgreSQL && word(at, "ONLY")) ++at;
    if (at == before.size()) return false;
    // An unfinished SET or INSERT list has no bound target yet. Keep @t
    // separate from the catalog identifier [@t], even for missing bindings.
    const bool local = sqlServerVariableAt(at);
    if (!local && !ident(before[at])) return false;
    std::vector<std::string> target{local ? before[at].value : canonical(before[at])};
    ++at;
    if (!local && dialect == Dialect::SQLServer && symbol(at, ".") && symbol(at + 1, ".")) {
      target.emplace_back();
      ++at;
    }
    while (!local && symbol(at, ".") && at + 1 < before.size() && ident(before[at + 1])) {
      target.push_back(canonical(before[at + 1]));
      at += 2;
    }
    const bool mysqlFields = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlGeneratedColumns);
    if (mysqlFields && word(at, "PARTITION") && symbol(at + 1, "(")) {
      at += 2;
      while (at < before.size() && ident(before[at])) {
        ++at;
        if (!symbol(at, ",")) break;
        ++at;
      }
      if (!symbol(at, ")")) return false;
      ++at;
    }
    std::string alias = target.back();
    if (word(at, "AS") && at + 1 < before.size() && ident(before[at + 1])) {
      alias = canonical(before[at + 1]);
      at += 2;
    } else if (update && at + 1 < before.size() && ident(before[at]) && word(at + 1, "SET")) {
      alias = canonical(before[at++]);
    }
    bool duplicateKey = false;
    if (insert && mysqlFields) {
      if (mysqlValuesSlot(target, at)) return true;
      depth = 0;
      for (std::size_t i = at; i < before.size(); ++i) {
        stop();
        if (symbol(i, "(")) ++depth;
        else if (symbol(i, ")") && depth) --depth;
        else if (!depth && word(i, "ON") && word(i + 1, "DUPLICATE") &&
                 word(i + 2, "KEY") && word(i + 3, "UPDATE")) {
          at = i + 3;
          duplicateKey = true;
          break;
        }
      }
    }
    const bool insertList = insert && !(mysqlFields && (duplicateKey || word(at, "SET")));
    std::set<std::string> assigned;
    if (insertList) {
      if (!qualifier.empty() || !symbol(at++, "(")) return false;
      while (at < before.size()) {
        if (!ident(before[at]) || !symbol(at + 1, ",")) return false;
        assigned.insert(key(canonical(before[at])));
        at += 2;
      }
    } else {
      if (!word(at++, duplicateKey ? "UPDATE" : "SET")) return false;
      std::size_t start = at;
      depth = 0;
      for (; at < before.size(); ++at) {
        if (symbol(at, "(") || symbol(at,"[")) ++depth;
        else if ((symbol(at, ")") || symbol(at,"]")) && depth) --depth;
        else if (!depth && (word(at, "WHERE") || word(at, "FROM") ||
                            word(at, "RETURNING") || word(at, "OUTPUT") ||
                            word(at, "ORDER") || word(at, "LIMIT"))) return false;
        else if (!depth && symbol(at, ",")) {
          // Only record syntactically simple assignments. Tuple assignment
          // and qualified multi-table UPDATE stay with ordinary completion.
          std::size_t column = start;
          if (mysql(dialect) && ident(before[start]) && symbol(start + 1, "."))
            column += 2;
          if (column + 1 >= at || !ident(before[column]) || !symbol(column + 1, "="))
            return false;
          assigned.insert(key(canonical(before[column])));
          start = at + 1;
        }
      }
      if (start != before.size()) {
        if (mysqlFields && symbol(before.size() - 1, "=")) {
          const auto column = before.size() - 2;
          const bool qualified = column == start + 2 && ident(before[start]) && symbol(start + 1, ".") &&
                                 relationKey(canonical(before[start])) == relationKey(alias);
          if ((start == column || qualified) && ident(before[column]))
            return generatedValueSlot(target, canonical(before[column]));
        }
        if (!mysql(dialect) || qualifier.size() != 1 || start + 2 != before.size() ||
            relationKey(qualifier.front()) != relationKey(alias)) return false;
      }
    }
    if (cursorQuery && cursorQuery->targetReference &&
        cursorQuery->targetReference->name == target &&
        cursorQuery->kind == (insert ? StatementKind::Insert : StatementKind::Update)) {
      const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
      const auto record = [&](const std::string &column) {
        if (column != identifierMarker) assigned.insert(key(column));
      };
      if (insertList)
        for (const auto &column : cursorQuery->columns) record(column);
      else if (!duplicateKey)
        for (const auto &assignment : cursorQuery->assignments)
          for (auto id : assignment.targets) {
            const auto &column = cursorQuery->expressions.at(id);
            if (!column.name.empty() && (column.name.size() == 1 || relationKey(column.name.front()) == relationKey(alias)))
              record(column.name.back());
          }
      if (cursorQuery->target) target = cursorQuery->target->name;
    }
    columnListTarget = std::move(target);
    mysqlWriteSlot = mysqlFields;
    sqlServerLocalWriteTarget = local;
    assignedColumns = std::move(assigned);
    expect = Expect::WriteColumn;
    return true;
  }
  bool outputIntoGrammar() {
    if (dialect!=Dialect::SQLServer || parameterPrefix) return false;
    std::optional<std::size_t> destination;
    bool dml=false, output=false, merge=false;
    std::size_t depth=0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(")) ++depth;
      else if (isSymbol(token,")") && depth) --depth;
      else if (!depth) {
        if (isSymbol(token,";") ||
            (!merge && (wordAt(before,i,"SELECT") || wordAt(before,i,"VALUES") || wordAt(before,i,"DEFAULT"))) ||
            (destination && (wordAt(before,i,"WHERE") || wordAt(before,i,"FROM")))) {
          dml=output=merge=false;
          destination.reset();
        } else if (wordAt(before,i,"MERGE")) {
          dml=merge=true;
        } else if (wordAt(before,i,"INSERT") || wordAt(before,i,"UPDATE") || wordAt(before,i,"DELETE")) {
          dml=true;
        } else if (dml && wordAt(before,i,"OUTPUT")) {
          output=true;
          destination.reset();
        } else if (output && wordAt(before,i,"INTO")) {
          output=false;
          destination=i+1;
        }
      }
    }
    if (!destination) return false;
    auto at=*destination;
    std::vector<std::string> target;
    const bool local = sqlServerVariableAt(at);
    if (local) target.push_back(before[at++].value);
    while (!local && at<before.size() && ident(before[at])) {
      target.push_back(canonical(before[at++]));
      if (at==before.size() || !isSymbol(before[at],".")) break;
      ++at;
    }
    if (at==before.size()) {
      if (!target.empty() && qualifier.empty()) return false;
      objectKind=CatalogObjectKind::Table;
      expect=Expect::CatalogObject;
      return true;
    }
    const auto open=openColumnList();
    if (target.empty() || !open || at!=*open) return false;
    for (auto i=at+1;i<before.size();i+=2)
      assignedColumns.insert(key(canonical(before[i])));
    bool comma=false;
    for (const auto &token:tokens) {
      if (token.range.begin<result.replacement.end || token.kind==TokenKind::Comment) continue;
      stop();
      if (isSymbol(token,",")) comma=true;
      else if (comma && ident(token)) {
        assignedColumns.insert(key(canonical(token)));
        comma=false;
      } else break;
    }
    columnListTarget=std::move(target);
    sqlServerLocalWriteTarget = local;
    expect=Expect::WriteColumn;
    return true;
  }
  bool referenceColumnGrammar() {
    const auto open = openColumnList();
    if (!open || *open < 2) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && before[i].kind == TokenKind::Word && fold(before[i].value) == spelling;
    };
    if (!word(0,"CREATE") && !word(0,"ALTER")) return false;
    std::size_t table = 1;
    if (word(0,"CREATE"))
      while (word(table,"GLOBAL") || word(table,"TEMPORARY") || word(table,"TEMP") || word(table,"UNLOGGED"))
        ++table;
    if (!word(table,"TABLE")) return false;
    std::vector<std::string> target;
    auto at = *open;
    while (at > table + 1 && ident(before[at - 1])) {
      target.push_back(canonical(before[--at]));
      if (at <= table + 1 || before[at - 1].kind != TokenKind::Symbol || before[at - 1].value != ".")
        break;
      --at;
    }
    if (target.empty() || !at || !word(at - 1,"REFERENCES")) return false;
    std::reverse(target.begin(), target.end());
    columnListTarget = std::move(target);
    const auto end = before.size() - std::size_t(nameSite.postgresPeriodColumn);
    for (auto i = *open + 1; i < end; i += 2)
      assignedColumns.insert(key(canonical(before[i])));
    expect = Expect::ReferenceColumn;
    return true;
  }
  std::shared_ptr<const TableDefinition> sqlServerWriteTable() const {
    const auto lookup = [&](const NameResolutionContext &context) {
      const auto *binding = sqlServerLocalTableBinding(context, columnListTarget.front());
      return binding && !binding->readOnly ? binding->definition : nullptr;
    };
    if (routineQueryContext) return lookup(*routineQueryContext);
    if (!routineHeader) return lookup(names);
    // An unfinished procedure statement may not have a query model yet.
    // The routine probe retains only declarations visible before the cursor.
    NameResolutionContext context;
    context.sqlServerTables = routine.sqlServerLocalTables;
    context.sqlServerScalarCaseSensitive = names.sqlServerScalarCaseSensitive;
    return lookup(context);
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
      const auto score = nameMatch(name, wanted, true);
      if (!score) return false;
      if (++matched <= owner.options.maxCatalogEntries) return true;
      owner.result.truncated = truncated = true;
      if (direct.accept(score)) return true;
      return !owner.bindingPrefix.empty() && name.rfind(owner.bindingPrefix, 0) == 0 && spelling.accept(score);
    }
  };

  void targetColumns() {
    if (columnListTarget.empty() || nameSite.informixRemoteRelation) return;
    if (dialect == Dialect::SQLServer && columnListTarget.size() == 3 && columnListTarget[1].empty()) {
      columnListTarget = sqlServerRelationCatalogName(columnListTarget, names);
      if (columnListTarget.empty()) return;
    }
    const auto *snapshot=alterActions?static_cast<const CatalogSnapshot *>(alterActions.get()):catalog;
    std::optional<NameResolutionContext> scoped;
    if (nameSite.informixDatabase) {
      scoped = names;
      scoped->database = *nameSite.informixDatabase;
    }
    const auto &lookup = scoped ? *scoped : names;
    const bool googleStream = nameSite.spannerStreamSelectedColumns &&
                              options.language.extension == SqlExtension::Spanner;
    const bool googleTtl = nameSite.ttlColumns && options.language.extension == SqlExtension::Spanner;
    const auto table = !sqlServerLocalWriteTarget && snapshot
        ? (googleStream || googleTtl) ? findSpannerGoogleRelation(*snapshot, names, columnListTarget, [&] { stop(); })
                       : snapshot->findTable(lookup, columnListTarget)
        : std::optional<TableDefinition>{};
    std::unordered_set<std::string> googleSelected;
    if (googleStream)
      for (const auto &column : *nameSite.spannerStreamSelectedColumns) googleSelected.insert(asciiUpper(column));
    const auto local = sqlServerLocalWriteTarget ? sqlServerWriteTable() : nullptr;
    const auto *definition = local ? local.get() : table ? &*table : nullptr;
    if (!definition) return;
    ColumnBudget budget(*this);
    for (const auto &column : definition->columns) {
      if (!budget.visit()) break;
      const bool computed = column.mysqlGenerated != MySqlGeneratedStorage::Ordinary;
      if (mysqlWriteSlot && computed && prefix.empty()) continue;
      if (assignedColumns.count(key(column.name)) || (googleStream && googleSelected.count(asciiUpper(column.name))) ||
          (nameSite.spannerStreamSelectedColumns && (postgresGeneratedColumn(column.postgresGenerated) ||
           std::find(definition->primaryKey.begin(), definition->primaryKey.end(), column.name) != definition->primaryKey.end())) ||
          (generationExpressionSlot && postgresGeneratedColumn(column.postgresGenerated)) ||
          (nameSite.postgresPeriodColumn && !possiblePostgresPeriodType(
              column.sqlType ? *column.sqlType : categoryType(column.type))) ||
          (nameSite.ttlColumns && (dialect == Dialect::TiDB
              ? !possibleTiDbTtlColumn(column.type, column.sqlType.get())
              : !possibleSpannerTtlColumn(column.sqlType.get())))) continue;
      if (!budget.accept(column.name)) continue;
      const bool primary = expect == Expect::ReferenceColumn && definition->primaryKeyKnown &&
          std::any_of(definition->primaryKey.begin(), definition->primaryKey.end(), [&](const auto &field) {
            return key(field) == key(column.name);
          });
      const auto generated = mysqlWriteSlot && computed ? " · 生成列 · DEFAULT" :
          column.postgresGenerated == PostgresGeneratedStorage::Virtual ? " · virtual generated" :
          column.postgresGenerated == PostgresGeneratedStorage::Stored ? " · stored generated" : "";
      add(column.name, spelling(column.name, quotedPrefix),
          columnListTarget.back() + " · " + valueTypeName(column.type) + (primary ? " · primary key" : "") + generated,
          CompletionKind::Column, primary ? 145 : 130, std::string::npos, 0, result.replacement, {}, column.comment);
    }
  }

  bool alterTableGrammar() {
    const auto word=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==spelling;
    };
    const auto symbol=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Symbol && before[i].value==spelling;
    };
    const auto identifier=[&](std::size_t i) { return i<before.size() && ident(before[i]); };
    const auto keywords=[&](std::vector<std::string> choices) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty()) keywordChoices=std::move(choices);
      expect=Expect::FixedKeywords;
      return true;
    };
    if (!word(0,"ALTER") || !word(1,"TABLE") || parameterPrefix) return false;
    const bool pg=dialect==Dialect::PostgreSQL, ms=dialect==Dialect::SQLServer;
    const bool nativePg = pg && usesCoreSqlGrammar(options.language.extension);
    const bool maria=dialect==Dialect::MariaDB, tidb=dialect==Dialect::TiDB;
    const bool tableGuard=pg || maria || options.language.extension == SqlExtension::Dameng;
    const bool dropGuard=tableGuard || tidb ||
        (ms && (options.language.extension != SqlExtension::None || options.language.sqlServerAtLeast(13)));
    const bool family=mysql(dialect), ora=dialect==Dialect::Oracle, sqlite=dialect==Dialect::SQLite;
    const bool mysqlSpecialIndexes =
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex);
    std::size_t at=2;
    if (tableGuard && word(at,"IF")) {
      if (at+1==before.size()) return keywords({"EXISTS"});
      if (!word(at+1,"EXISTS")) return false;
      at+=2;
    } else if (tableGuard && at==before.size() && !quotedPrefix && qualifier.empty()) {
      add("IF EXISTS","IF EXISTS","ALTER TABLE clause",CompletionKind::Keyword,135);
    }
    const bool only = nativePg && word(at, "ONLY");
    if (only) ++at;
    else if (nativePg && at == before.size() && !quotedPrefix && qualifier.empty())
      add("ONLY", "ONLY", "ALTER TABLE inheritance scope", CompletionKind::Keyword, 135);
    if (pg && options.language.extension == SqlExtension::None && at == 2 && before.size() == 2 &&
        !quotedPrefix && qualifier.empty())
      add("ALL IN TABLESPACE", "ALL IN TABLESPACE", "ALTER TABLE tablespace selection", CompletionKind::Keyword, 135);
    const bool wrapped = only && symbol(at, "(");
    if (wrapped) ++at;
    std::vector<std::string> target;
    while (identifier(at)) {
      target.push_back(canonical(before[at++]));
      if (!symbol(at,".")) break;
      ++at;
      if (!identifier(at)) return false;
    }
    if (target.empty()) return false;
    if (wrapped) {
      if (!symbol(at, ")")) return false;
      ++at;
    }
    if (nativePg && !only && symbol(at, "*")) ++at;
    if (nameSite.postgresPeriodColumn) {
      columnListTarget = std::move(target);
      expect = Expect::WriteColumn;
      return true;
    }
    auto action=at;
    std::size_t depth=0;
    const bool partitionAction = dialect == Dialect::MySQL && word(at + 1, "PARTITION");
    for (std::size_t i=action;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++depth;
      else if (symbol(i,")") && depth) --depth;
      else if (!depth && symbol(i,",") && !partitionAction) action=i+1;
    }
    if (pg && options.language.extension == SqlExtension::None && word(action, "SET") &&
        action + 1 == before.size()) {
      std::vector<std::string> choices{"LOGGED", "UNLOGGED", "WITHOUT CLUSTER", "TABLESPACE"};
      if (options.language.postgresAtLeast(15)) choices.emplace_back("ACCESS METHOD");
      return keywords(std::move(choices));
    }
    const bool nativeSqlServer = ms && options.language.extension == SqlExtension::None;
    if (nativeSqlServer && word(at, "WITH")) {
      if (before.size() == at + 1) return keywords({"CHECK", "NOCHECK"});
      if (before.size() == at + 2 && (word(at + 1, "CHECK") || word(at + 1, "NOCHECK")))
        return keywords({"ADD", "CHECK CONSTRAINT", "NOCHECK CONSTRAINT"});
    }
    const bool spannerGoogle = options.language.extension == SqlExtension::Spanner;
    const bool spannerPg = options.language.extension == SqlExtension::SpannerPostgres;
    // An empty column name is a confirmed absence; a missing snapshot is unknown.
    std::optional<bool> hasPolicy;
    if ((spannerGoogle || spannerPg) && catalog && action == at && action + 1 >= before.size() &&
        qualifier.empty() && !quotedPrefix) {
      const auto table = spannerGoogle ? findSpannerGoogleRelation(*catalog, names, target, [&] { stop(); })
                                       : catalog->findTable(names, target);
      if (table && table->spannerTtlColumn) hasPolicy = !table->spannerTtlColumn->empty();
    }
    if (action==before.size() && qualifier.empty() && !quotedPrefix) {
      if (isDorisGrammar(options.language.extension))
        return keywords({"ADD COLUMN", "DROP COLUMN", "MODIFY COLUMN", "ORDER BY", "RENAME COLUMN",
                         "ADD INDEX", "DROP INDEX"});
      std::vector<std::string> choices{ms?"ADD":"ADD COLUMN","DROP COLUMN"};
      if (!sqlite) choices.push_back("ADD CONSTRAINT");
      if (family) choices.emplace_back("COMMENT");
      if (nativeSqlServer && action == at)
        choices.insert(choices.end(), {"CHECK CONSTRAINT", "NOCHECK CONSTRAINT", "WITH CHECK", "WITH NOCHECK", "SWITCH"});
      if (ora && action == at && (options.language.extension == SqlExtension::None ||
                                  options.language.extension == SqlExtension::Dameng))
        choices.insert(choices.end(), {"ENABLE CONSTRAINT", "DISABLE CONSTRAINT"});
      if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None)
        choices.insert(choices.end(), {"ENABLE KEYS", "DISABLE KEYS", "FORCE", "DEFAULT CHARACTER SET",
                                      "DEFAULT COLLATE", "CONVERT TO CHARACTER SET"});
      if (mysqlSpecialIndexes)
        choices.insert(choices.end(), {"ADD FULLTEXT INDEX", "ADD SPATIAL INDEX"});
      if (featureStatus(dialect, options.language, SqlFeature::MySqlOnlineDdl) == FeatureStatus::Available)
        choices.insert(choices.end(), {"ALGORITHM", "LOCK"});
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlAlterIndex))
        choices.insert(choices.end(), {"ADD INDEX", "ADD UNIQUE INDEX", "DROP INDEX", "RENAME INDEX"});
      else if (options.language.extension == SqlExtension::StarRocks)
        choices.insert(choices.end(), {"ADD INDEX", "DROP INDEX"});
      if (pg || ms || family || options.language.extension == SqlExtension::Dameng)
        choices.emplace_back("ALTER COLUMN");
      if (nativePg)
        choices.insert(choices.end(), {"ENABLE ROW LEVEL SECURITY", "DISABLE ROW LEVEL SECURITY",
            "FORCE ROW LEVEL SECURITY", "NO FORCE ROW LEVEL SECURITY", "ENABLE TRIGGER", "DISABLE TRIGGER",
            "ENABLE RULE", "DISABLE RULE", "ENABLE ALWAYS", "ENABLE REPLICA", "REPLICA IDENTITY"});
      if (pg && options.language.extension == SqlExtension::None) {
        choices.insert(choices.end(), {"CLUSTER ON", "SET WITHOUT CLUSTER", "SET LOGGED", "SET UNLOGGED", "SET TABLESPACE"});
        if (options.language.postgresAtLeast(15)) choices.emplace_back("SET ACCESS METHOD");
      }
      if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None)
        choices.emplace_back("DROP FOREIGN KEY");
      if (nativePg && options.language.postgresAtLeast(10) && action == at)
        choices.insert(choices.end(), {"ATTACH PARTITION", "DETACH PARTITION"});
      if (!ms && !spannerPg) choices.push_back("RENAME COLUMN");
      if (action == at && (spannerGoogle || spannerPg)) {
        if (hasPolicy != true) choices.emplace_back(spannerGoogle ? "ADD ROW DELETION POLICY" : "ADD TTL");
        if (hasPolicy != false) {
          choices.emplace_back(spannerGoogle ? "REPLACE ROW DELETION POLICY" : "ALTER TTL");
          choices.emplace_back(spannerGoogle ? "DROP ROW DELETION POLICY" : "DROP TTL");
        }
      }
      if (family || ora) choices.push_back(ora?"MODIFY":"MODIFY COLUMN");
      if (family) choices.push_back("CHANGE COLUMN");
      if (dialect == Dialect::MySQL && action == at) {
        using Kind = PartitionOperationKind;
        choices.push_back("PARTITION BY");
        for (const auto kind : {Kind::Remove, Kind::Add, Kind::Reorganize, Kind::Coalesce, Kind::Drop, Kind::Truncate,
                                Kind::Analyze, Kind::Check, Kind::Optimize, Kind::Rebuild, Kind::Repair,
                                Kind::Exchange, Kind::DiscardTablespace, Kind::ImportTablespace})
          choices.push_back(partitionOperationName(kind));
      }
      return keywords(std::move(choices));
    }
    if (dialect == Dialect::MySQL && action == at) {
      if (word(at, "PARTITION")) {
        if (at + 1 == before.size()) return keywords({"BY"});
        if (at + 2 == before.size() && word(at + 1, "BY"))
          return keywords({"RANGE", "LIST", "HASH", "KEY", "LINEAR"});
      }
      if (word(at, "REMOVE") && at + 1 == before.size()) return keywords({"PARTITIONING"});
      if (at + 1 == before.size()) {
        for (const std::string_view command : {"COALESCE", "REORGANIZE", "TRUNCATE", "ANALYZE", "CHECK", "OPTIMIZE",
                                               "REBUILD", "REPAIR", "EXCHANGE", "DISCARD", "IMPORT"})
          if (word(at, command)) return keywords({"PARTITION"});
      }
      if (word(at + 1, "PARTITION")) {
        if (at + 2 == before.size()) {
          if (word(at, "ADD")) return keywords({"PARTITIONS"});
          if (!word(at, "DROP") && !word(at, "COALESCE") && !word(at, "EXCHANGE") && !word(at, "REORGANIZE"))
            return keywords({"ALL"});
        }
        if ((word(at, "ADD") && symbol(at + 2, "(") && at + 3 == before.size()) ||
            (word(at, "REORGANIZE") && symbol(before.size() - 1, "(") && word(before.size() - 2, "INTO")))
          return keywords({"PARTITION"});
        if (word(at, "REORGANIZE") && identifier(before.size() - 1) &&
            (at + 3 == before.size() || symbol(before.size() - 2, ",")))
          return keywords({"INTO"});
        if (word(at, "EXCHANGE") && identifier(at + 2)) {
          if (at + 3 == before.size()) return keywords({"WITH TABLE"});
          if (at + 4 == before.size() && word(at + 3, "WITH")) return keywords({"TABLE"});
          if (word(at + 4, "TABLE")) {
            auto end = at + 5;
            while (identifier(end)) {
              ++end;
              if (!symbol(end, ".")) break;
              ++end;
            }
            if (end == before.size() && (end == at + 5 || symbol(end - 1, ".")))
              return false; // Let the exchange target's parser site restrict candidates to tables.
            if (end == before.size()) return keywords({"WITH VALIDATION", "WITHOUT VALIDATION"});
            if (end + 1 == before.size() && (word(end, "WITH") || word(end, "WITHOUT")))
              return keywords({"VALIDATION"});
          }
        }
        if ((word(at, "DISCARD") || word(at, "IMPORT")) && identifier(before.size() - 1))
          return keywords({"TABLESPACE"});
      }
    }
    if (pg && usesCoreSqlGrammar(options.language.extension)) {
      auto suffix = action + 1;
      if (word(action, "NO")) {
        if (suffix == before.size()) return keywords({"FORCE ROW LEVEL SECURITY"});
        if (word(suffix, "FORCE")) ++suffix;
      }
      if (word(action, "ENABLE") || word(action, "DISABLE") || word(action, "FORCE") ||
          (word(action, "NO") && word(action + 1, "FORCE"))) {
        if (suffix == before.size()) return keywords({"ROW LEVEL SECURITY"});
        if (suffix + 1 == before.size() && word(suffix, "ROW"))
          return keywords({"LEVEL SECURITY"});
        if (suffix + 2 == before.size() && word(suffix, "ROW") && word(suffix + 1, "LEVEL"))
          return keywords({"SECURITY"});
      }
    }
    const auto columns=[&](std::vector<std::string> choices) {
      if (!qualifier.empty()) return false;
      if (action>at) {
        const auto end=before[action-1].range.begin;
        const auto completed=compile(dialect,source.substr(base,end-base),options.language,catalog,names);
        if (completed->ok() && completed->model.roots.size()==1) {
          auto overlay=std::make_unique<ScriptContext>(dialect,catalog,names);
          if (!overlay->observe(completed->model,completed->model.roots.front()))
            alterActions=std::move(overlay);
        }
      }
      if (!quotedPrefix)
        for (const auto &choice:choices)
          add(choice,choice,"ALTER TABLE clause",CompletionKind::Keyword,135);
      columnListTarget=std::move(target);
      expect=Expect::WriteColumn;
      return true;
    };
    const bool drop=word(action,"DROP"), alter=word(action,"ALTER"), rename=word(action,"RENAME");
    const bool modify=word(action,"MODIFY"), change=word(action,"CHANGE");
    if (nameSite.mysqlPlacementAnchor) {
      for (const auto &column : nameSite.mysqlPlacementExcluded) assignedColumns.insert(key(column));
      punctuationCompletion = true;
      return columns({});
    }
    if (isDorisGrammar(options.language.extension) && nameSite.kind == NameCompletionKind::TableColumn &&
        (word(action, "ORDER") || word(before.size() - 1, "AFTER"))) {
      for (const auto &column : nameSite.dorisExcludedColumns) assignedColumns.insert(key(column));
      return columns({});
    }
    const bool addColumn=word(action,"ADD");
    if (action == at && action + 1 == before.size() && qualifier.empty() && !quotedPrefix) {
      const bool allowAdd = addColumn && hasPolicy != true;
      const bool allowDrop = drop && hasPolicy != false;
      if (spannerPg && (allowAdd || allowDrop || (alter && hasPolicy != false)))
        add("TTL", "TTL", "Spanner retention policy", CompletionKind::Keyword, 145);
      if (spannerGoogle) {
        if (word(action, "REPLACE")) {
          if (hasPolicy == false) return keywords({});
          return keywords({"ROW DELETION POLICY"});
        }
        if (allowAdd || allowDrop)
          add("ROW DELETION POLICY", "ROW DELETION POLICY", "Spanner retention policy", CompletionKind::Keyword, 145);
      }
    }
    if (drop && nativeSqlServer && action + 1 == before.size())
      return keywords({"COLUMN", "CONSTRAINT"});
    if (drop && dialect == Dialect::MySQL && options.language.extension == SqlExtension::None) {
      if (action + 1 == before.size() && qualifier.empty() && !quotedPrefix)
        add("FOREIGN KEY", "FOREIGN KEY ", "foreign key constraint", CompletionKind::Keyword, 145);
      if (word(action + 1, "FOREIGN") && action + 2 == before.size()) return keywords({"KEY"});
    }
    if (alter && action + 1 == before.size() && qualifier.empty() && !quotedPrefix &&
        featureStatus(dialect, options.language, SqlFeature::MySqlIndexVisibility) == FeatureStatus::Available) {
      add("INDEX", "INDEX ", "index visibility", CompletionKind::Keyword, 150);
      if (dialect == Dialect::MariaDB)
        add("KEY", "KEY ", "ignore index", CompletionKind::Keyword, 145);
    }
    if ((addColumn || drop) && action + 1 == before.size() && qualifier.empty() &&
        !quotedPrefix && isOlapExtension(options.language.extension))
      add("INDEX", "INDEX ", isDorisGrammar(options.language.extension) ? "Doris / SelectDB table index" :
          "StarRocks table index", CompletionKind::Keyword, 150);
    if ((addColumn || drop || rename) && action + 1 == before.size() && qualifier.empty() &&
        !quotedPrefix && hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlAlterIndex)) {
      add("INDEX", "INDEX ", "table index", CompletionKind::Keyword, 150);
      add("KEY", "KEY ", "table index", CompletionKind::Keyword, 145);
      if (addColumn) add("UNIQUE INDEX", "UNIQUE INDEX ", "unique table index", CompletionKind::Keyword, 145);
    }
    if (mysqlSpecialIndexes && addColumn && qualifier.empty()) {
      const auto kind = action + 1;
      const bool fulltext = word(kind, "FULLTEXT");
      if (kind == before.size() && !quotedPrefix) {
        add("FULLTEXT", "FULLTEXT ", "full-text index", CompletionKind::Keyword, 145);
        add("SPATIAL", "SPATIAL ", "spatial index", CompletionKind::Keyword, 145);
      }
      if (fulltext || word(kind, "SPATIAL")) {
        auto opening = kind + 1;
        if (opening == before.size()) return keywords({"INDEX", "KEY"});
        if (word(opening, "INDEX") || word(opening, "KEY")) ++opening;
        if (identifier(opening)) ++opening;
        const auto last = before.size() - 1;
        if (!symbol(opening, "(")) return false;
        if (depth == 0 && fulltext && !quotedPrefix) {
          if (symbol(last, ")")) return keywords({"WITH PARSER"});
          if (word(last, "WITH") && symbol(last - 1, ")")) return keywords({"PARSER"});
        }
        if (openColumnList() == opening && (symbol(last, "(") || symbol(last, ","))) {
          const auto columnsFrom = [&](const ModelStatement &statement) {
            if (statement.kind != StatementKind::Alter || !statement.ddl ||
                statement.ddl->name != target || statement.tables.empty()) return false;
            const auto &table = statement.tables.back();
            if (table.definition)
              for (const auto &column : table.definition->columns) {
                stop();
                if (listColumns.size() >= options.maxCatalogEntries) {
                  result.truncated = true;
                  break;
                }
                listColumns.push_back(column.name);
              }
            return true;
          };
          if (!cursorQuery || !columnsFrom(*cursorQuery)) {
            auto prefixSql = source.substr(base, before.back().range.end - base);
            prefixSql += " __nvd_index_column__)";
            const auto partial = compile(dialect, std::move(prefixSql), options.language, catalog, names);
            if (partial->syntaxValid && partial->model.roots.size() == 1)
              columnsFrom(partial->model.at(partial->model.roots.front() - 1));
          }
          excludeEarlierListColumns(opening);
          expect = Expect::ColumnList;
          return true;
        }
        return false;
      }
    }
    if (dialect == Dialect::MySQL && action == at && action + 1 == before.size() &&
        (drop || addColumn) && qualifier.empty() && !quotedPrefix)
      add("PARTITION", "PARTITION", "partition operation", CompletionKind::Keyword, 145);
    if ((!drop && !alter && !rename && !modify && !change && !addColumn) ||
        (alter && !pg && !ms && !family) || (rename && ms) ||
        (modify && !ora && !family) || (change && !family)) return false;
    auto slot=action+1;
    const bool explicitColumn=word(slot,"COLUMN");
    if (explicitColumn) ++slot;
    const bool addGuard=tableGuard || (tidb && explicitColumn);
    if (addColumn && addGuard && word(slot,"IF")) {
      if (slot+1==before.size()) return keywords({"NOT EXISTS"});
      if (!word(slot+1,"NOT")) return false;
      if (slot+2==before.size()) return keywords({"EXISTS"});
      if (!word(slot+2,"EXISTS")) return false;
      slot+=3;
      if (slot==before.size()) {
        expect=Expect::ObjectDeclaration;
        return true;
      }
    }
    const bool replacementGuard = (modify || change) &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlGuardedColumnReplacement);
    if (replacementGuard && word(slot,"IF")) {
      if (slot+1==before.size()) return keywords({"EXISTS"});
      if (!word(slot+1,"EXISTS")) return false;
      slot += 2;
    }
    if (drop && dropGuard && word(slot,"IF")) {
      if (slot+1==before.size()) return keywords({"EXISTS"});
      if (!word(slot+1,"EXISTS")) return false;
      slot+=2;
    }
    if (drop && slot==before.size()) {
      if (explicitColumn)
        return columns(dropGuard && slot==action+2?std::vector<std::string>{"IF EXISTS"}:std::vector<std::string>{});
      if (sqlite && !explicitColumn) return keywords({"COLUMN"});
      if (slot!=action+1) return columns({});
      std::vector<std::string> choices{"COLUMN","CONSTRAINT"};
      if (family) choices.push_back("PRIMARY KEY");
      if (dropGuard) choices.push_back("IF EXISTS");
      return columns(std::move(choices));
    }
    if (drop && !explicitColumn && (word(slot,"CONSTRAINT") || word(slot,"PRIMARY")))
      return false;
    if (rename && !explicitColumn) {
      if (slot==before.size())
        return pg?columns({"COLUMN","TO"}):keywords({"COLUMN","TO"});
      if (word(slot,"TO")) {
        expect=Expect::ObjectDeclaration;
        return true;
      }
    }
    if (modify && ora && symbol(slot,"(")) {
      ++slot;
      // Oracle grouped MODIFY entries start after the opening parenthesis or
      // the last comma in that same group, outside type/default expressions.
      std::size_t nesting=1;
      for (auto i=slot;i<before.size() && nesting;++i) {
        if (symbol(i,"(")) ++nesting;
        else if (symbol(i,")")) --nesting;
        else if (nesting==1 && symbol(i,",")) slot=i+1;
      }
    }
    if (slot==before.size() && (alter || rename || modify || change)) {
      if (alter && ms && !explicitColumn) return keywords({"COLUMN"});
      std::vector<std::string> choices;
      const bool guarded = replacementGuard && slot > action + 1 + std::size_t(explicitColumn);
      if (!explicitColumn && !ora && !guarded) choices.emplace_back("COLUMN");
      if (replacementGuard && !guarded) choices.emplace_back("IF EXISTS");
      return columns(std::move(choices));
    }
    if (!identifier(slot)) {
      if (addColumn && slot==before.size()) {
        if (addGuard)
          return explicitColumn?keywords({"IF NOT EXISTS"}):keywords({"COLUMN","CONSTRAINT","IF NOT EXISTS"});
        if (!explicitColumn)
          return ms?keywords({"CONSTRAINT"}):sqlite?keywords({"COLUMN"}):keywords({"COLUMN","CONSTRAINT"});
        expect=Expect::ObjectDeclaration;
        return true;
      }
      return false;
    }
    const bool canSetGeneration = featureStatus(dialect, options.language,
        SqlFeature::PostgresSetGenerationExpression) == FeatureStatus::Available;
    const bool canDropGeneration = featureStatus(dialect, options.language,
        SqlFeature::PostgresDropGenerationExpression) == FeatureStatus::Available;
    if (slot+1==before.size() && qualifier.empty()) {
      if (drop && pg) return keywords({"CASCADE","RESTRICT"});
      if (rename && (explicitColumn || pg)) return keywords({"TO"});
      if (alter && pg) {
        std::vector<std::string> choices{"TYPE","SET DATA TYPE","SET DEFAULT","DROP DEFAULT","SET NOT NULL","DROP NOT NULL"};
        if (canSetGeneration) choices.push_back("SET EXPRESSION AS");
        if (canDropGeneration) choices.push_back("DROP EXPRESSION");
        return keywords(std::move(choices));
      }
      if (alter && family) return keywords({"SET DEFAULT","DROP DEFAULT"});
      if (change) { expect=Expect::ObjectDeclaration; return true; }
    }
    if (alter && (pg || family) && (word(slot+1,"SET") || word(slot+1,"DROP"))) {
      const bool setting = word(slot+1, "SET");
      if (slot+2==before.size()) {
        if (!pg) return keywords({"DEFAULT"});
        std::vector<std::string> choices{"DEFAULT", "NOT NULL"};
        if (setting) choices.push_back("DATA TYPE");
        if (setting ? canSetGeneration : canDropGeneration)
          choices.push_back(setting ? "EXPRESSION AS" : "EXPRESSION");
        return keywords(std::move(choices));
      }
      if (word(slot+2, "EXPRESSION")) {
        if (setting && canSetGeneration) {
          if (slot+3==before.size()) return keywords({"AS"});
          if (word(slot+3, "AS") && symbol(slot+4, "(") && depth) {
            generationExpressionSlot = true;
            assignedColumns.insert(key(canonical(before[slot])));
            return columns({});
          }
        } else if (!setting && canDropGeneration) {
          if (slot+3==before.size()) return keywords({"IF EXISTS"});
          if (word(slot+3, "IF") && slot+4==before.size()) return keywords({"EXISTS"});
        }
      }
      if (pg && slot+3==before.size() && word(slot+1,"SET") && word(slot+2,"DATA"))
        return keywords({"TYPE"});
      if (pg && slot+3==before.size() && word(slot+2,"NOT")) return keywords({"NULL"});
    }
    auto type=slot+1;
    if (change && identifier(type)) ++type;
    if ((alter && ms) || modify || addColumn || (change && type==slot+2)) {
      if (type+2*qualifier.size()!=before.size()) return false;
      if (addColumn && (word(slot,"CONSTRAINT") || word(slot,"PRIMARY") || word(slot,"FOREIGN") ||
                        word(slot,"CHECK") || word(slot,"UNIQUE"))) return false;
      expect=Expect::Type;
      return true;
    }
    if (addColumn || (rename && word(slot+1,"TO"))) {
      expect=Expect::ObjectDeclaration;
      return true;
    }
    return false;
  }

  bool triggerRowGrammar() {
    if (!catalog || parameterPrefix || qualifier.size()!=1 || before.empty()) return false;
    const auto row=fold(qualifier.front());
    if (row!="NEW" && row!="OLD") return false;
    if (std::any_of(visible.begin(),visible.end(),[&](const auto &relation) {
          return !relation.table.pseudo && fold(relation.alias)==row;
        })) return false;
    std::optional<std::size_t> trigger;
    auto start=before.size();
    while (start && !trigger) {
      --start;
      if ((start&63u)==0) stop();
      trigger=triggerKeyword(before,start);
    }
    if (!trigger || triggerTerminator(before,*trigger+1)<before.size()) return false;
    auto at=*trigger+1;
    while (at<before.size() && !wordAt(before,at,"ON")) {
      if ((at&63u)==0) stop();
      ++at;
    }
    if (++at>=before.size() || !ident(before[at++])) return false;
    while (at<before.size() && isSymbol(before[at],".")) {
      if (++at>=before.size() || !ident(before[at++])) return false;
    }
    const bool sqlite=dialect==Dialect::SQLite;
    if (wordAt(before,at,"FOR") && wordAt(before,at+1,"EACH") && wordAt(before,at+2,"ROW")) at+=3;
    else if (!sqlite) return false;
    if (!sqlite && (wordAt(before,at,"PRECEDES") || wordAt(before,at,"FOLLOWS"))) {
      if (++at>=before.size() || !ident(before[at++])) return false;
    }
    if (at>=before.size()-1) return false;
    const auto begin=before[start].range.begin,end=before[at-1].range.end;
    const auto header=source.substr(begin,end-begin);
    const auto parsedHeader=compile(dialect,header+(sqlite?" BEGIN SELECT 1; END":" SET @nvd_completion = 1"),
                                    options.language,catalog,names);
    if (!parsedHeader->syntaxValid || parsedHeader->model.roots.size()!=1) return false;
    const auto &statement=parsedHeader->model.at(parsedHeader->model.roots.front()-1);
    if (!statement.trigger || statement.trigger->drop) return false;
    expect=Expect::ColumnList;

    if (!sqlite) {
      auto step=at;
      for (auto i=at;i<before.size();++i) {
        if ((i&63u)==0) stop();
        if (isSymbol(before[i],";") || wordAt(before,i,"BEGIN")) step=i+1;
      }
      if (wordAt(before,step,"SET")) {
        bool assigned=false;
        std::size_t depth=0;
        for (auto i=step+1;i<before.size();++i) {
          if ((i&63u)==0) stop();
          if (isSymbol(before[i],"(")) ++depth;
          else if (isSymbol(before[i],")") && depth) --depth;
          else if (!depth && isSymbol(before[i],"=")) assigned=true;
          else if (!depth && isSymbol(before[i],",")) assigned=false;
        }
        if (!assigned && (row=="OLD" || statement.trigger->timing!=TriggerTiming::Before)) return true;
      }
    }
    const auto image=std::find_if(statement.tables.begin(),statement.tables.end(),[&](const auto &table) {
      return table.pseudo && fold(table.alias)==row;
    });
    if (image==statement.tables.end() || !image->definition) return true;
    std::size_t visited=0;
    for (const auto &column:image->definition->columns) {
      if (++visited>options.maxCatalogEntries) {result.truncated=true; break;}
      add(column.name,spelling(column.name,quotedPrefix),row+" · "+valueTypeName(column.type),CompletionKind::Column,145);
    }
    return true;
  }

  // Policy names in DDL are identifiers, but references in PROPERTIES
  // are literal payloads. Never reuse database-qualified index spellings.
  void dorisPolicyCandidates(InspectionKind kind, bool literal) {
    const auto label = detail::dorisPolicyKeyword(kind);
    const auto offer = [&](const std::string &name, bool builtin) {
      stop();
      if (name.empty()) return;
      if (!literal) {
        add(name, spelling(name, quotedPrefix || fold(name) == "IF"), label, CompletionKind::Index, 151);
        return;
      }
      if (name.find_first_of("\\\r\n") != std::string::npos || name.find('\0') != std::string::npos) return;
      if ((kind == InspectionKind::DorisTokenFilters || kind == InspectionKind::DorisCharFilters) &&
          name.find(',') != std::string::npos) return;
      std::string text = "'";
      for (char c : name) {
        if (c == '\'') text += '\'';
        text += c;
      }
      text += '\'';
      add(name, text, label, CompletionKind::Snippet, builtin ? 145 : 155);
    };
    if (literal) for (const auto &entry : detail::dorisBuiltinPolicies)
      if (entry.listing == kind) offer(entry.name, true);
    if (!catalog) return;
    const auto cap = options.maxCatalogEntries;
    const auto entries = catalog->listDorisIndexPolicies(kind, cap + 1);
    result.truncated |= entries.size() > cap;
    for (std::size_t i = 0; i < std::min(cap, entries.size()); ++i) offer(entries[i], false);
  }

  bool dorisIndexPropertyGrammar() {
    if ((!nameSite.dorisPropertyMethod && !nameSite.dorisPropertyPolicy) ||
        !isDorisGrammar(options.language.extension)) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!qualifier.empty() || quotedPrefix || parameterPrefix) return true;
    const auto method = nameSite.dorisPropertyMethod.value_or(DorisIndexType::Implicit);
    auto used = nameSite.dorisPropertyKeys;
    auto componentType = nameSite.dorisComponentType;
    const auto &valueFor = nameSite.dorisPropertyValueFor;
    const bool hasEquals = completionSymbolFollows('=');
    // A cursor probe stops at the unfinished atom. Look only across
    // consecutive, complete sibling assignments in the same option list.
    // An expression, closing parenthesis or statement boundary ends it.
    auto next = nextCompletionToken();
    const auto atom = [&] {
      return next != tokens.end() && (next->kind == TokenKind::Word || next->kind == TokenKind::Identifier ||
          next->kind == TokenKind::String || next->kind == TokenKind::Number);
    };
    if (valueFor.empty() && hasEquals) {
      advanceCompletionToken(next);
      if (atom()) advanceCompletionToken(next);
    }
    for (std::size_t count = 0; count < 128 && next != tokens.end() && isSymbol(*next, ","); ++count) {
      stop();
      advanceCompletionToken(next);
      if (!atom()) break;
      const auto key = asciiUpper(next->value);
      advanceCompletionToken(next);
      if (next == tokens.end() || !isSymbol(*next, "=")) break;
      advanceCompletionToken(next);
      if (!atom()) break;
      used.push_back(key);
      if (key == "TYPE" && componentType.empty()) componentType = asciiUpper(next->value);
      advanceCompletionToken(next);
    }
    const auto property = [&](const std::string &name, std::initializer_list<const char *> examples) {
      const auto upper = asciiUpper(name);
      if (!valueFor.empty()) {
        if (valueFor == upper)
          for (const std::string value : examples)
            add(value, "'" + value + "'", name, CompletionKind::Snippet, 150);
        return;
      }
      if (std::find(used.begin(), used.end(), upper) != used.end()) return;
      const auto quoted = "'" + name + "'";
      if (hasEquals) add(name, quoted, "Doris 索引属性", CompletionKind::Snippet, 150);
      else {
        const std::string sample = examples.size() ? *examples.begin() : "";
        const auto start = quoted + " = '";
        add(name, start + sample + "'", "Doris 索引属性", CompletionKind::Snippet, 150,
            start.size(), sample.size());
      }
    };
    if (nameSite.dorisPropertyPolicy) {
      using Kind = InspectionKind;
      const auto kind = *nameSite.dorisPropertyPolicy;
      if (kind == Kind::DorisAnalyzers || kind == Kind::DorisNormalizers) {
        if (kind == Kind::DorisAnalyzers) {
          property("tokenizer", {});
          if (valueFor == "TOKENIZER") dorisPolicyCandidates(Kind::DorisTokenizers, true);
        }
        property("char_filter", {});
        property("token_filter", {});
        if (valueFor == "CHAR_FILTER") dorisPolicyCandidates(Kind::DorisCharFilters, true);
        if (valueFor == "TOKEN_FILTER") dorisPolicyCandidates(Kind::DorisTokenFilters, true);
        return true;
      }
      property("type", {});
      if (valueFor == "TYPE") {
        for (const auto &entry : detail::dorisBuiltinPolicies)
          if (entry.listing == kind) property("type", {entry.name});
        if (kind == Kind::DorisTokenizers && detail::dorisPolicy415(options.language) != false)
          property("type", {"ik_smart", "ik_max_word"});
      }
      const auto &type = componentType;
      if (kind == Kind::DorisTokenizers) {
        if (type == "NGRAM" || type == "EDGE_NGRAM") {
          property("min_gram", {"1"});
          property("max_gram", {"2"});
          property("token_chars", {"letter", "digit", "whitespace", "punctuation", "symbol"});
          if (type == "NGRAM" && detail::dorisPolicy415(options.language) != false)
            property("max_ngram_diff", {"1"});
        } else if (type == "CHAR_GROUP")
          property("tokenize_on_chars", {"whitespace", "letter", "digit", "punctuation", "symbol", "cjk"});
        else if (type == "BASIC") property("extra_chars", {});
      }
      if (kind == Kind::DorisCharFilters && type == "CHAR_REPLACE") {
        property("char_filter_pattern", {});
        property("char_filter_replacement", {" "});
      }
      return true;
    }
    if (method == DorisIndexType::NgramBf) {
      property("gram_size", {"2", "3"});
      property("bf_size", {"256", "1024"});
    } else if (method == DorisIndexType::Ann) {
      property("index_type", {"hnsw", "ivf"});
      property("metric_type", {"l2_distance", "inner_product"});
      property("dim", {"128"});
    } else if (method == DorisIndexType::Inverted || method == DorisIndexType::Implicit) {
      if (detail::dorisPolicyAvailable(options.language, InspectionKind::DorisAnalyzers) &&
          std::find(used.begin(), used.end(), "NORMALIZER") == used.end()) {
        property("analyzer", {});
        if (valueFor == "ANALYZER") dorisPolicyCandidates(InspectionKind::DorisAnalyzers, true);
      }
      if (detail::dorisPolicyAvailable(options.language, InspectionKind::DorisNormalizers) &&
          std::find(used.begin(), used.end(), "ANALYZER") == used.end()) {
        property("normalizer", {});
        if (valueFor == "NORMALIZER") dorisPolicyCandidates(InspectionKind::DorisNormalizers, true);
      }
      property("parser", {"unicode", "english", "chinese", "none"});
      property("lower_case", {"true", "false"});
      property("support_phrase", {"true", "false"});
      property("ignore_above", {});
    }
    return true;
  }

  bool olapOutputKey() {
    if ((!nameSite.starRocksViewKey && !nameSite.olapTableIndexKey) ||
        !isOlapExtension(options.language.extension) || parameterPrefix || !qualifier.empty()) return false;
    // Table definitions have no source projection. For an MV, prefer
    // the exact query containing the cursor, then its parsed header.
    if (nameSite.starRocksViewKey) for (const auto *program : programs) {
      for (const auto &query : program->queries) {
        stop();
        if (!query.ddl || !query.source || !query.ddl->olap || !query.ddl->olap->view) continue;
        const auto &ddl = *query.ddl;
        const auto &layout = *ddl.olap;
        const auto &view = *layout.view;
        const auto hasMarker = [&](const auto &items) {
          return std::find(items.begin(), items.end(), marker) != items.end();
        };
        const auto skip = [&](const auto &items) {
          for (const auto &item : items) {
            stop();
            if (item != marker) assignedColumns.insert(key(item));
          }
        };
        if (hasMarker(layout.distributionColumns)) skip(layout.distributionColumns);
        else if (hasMarker(layout.sortColumns)) skip(layout.sortColumns);
        else if (view.partitionColumn && (*view.partitionColumn == marker ||
                                         hasMarker(view.additionalPartitionColumns))) {
          if (*view.partitionColumn != marker) assignedColumns.insert(key(*view.partitionColumn));
          skip(view.additionalPartitionColumns);
          if (!quotedPrefix && view.dateTruncUnit.empty() && view.str2dateFormat.empty() &&
              view.additionalPartitionColumns.empty() && !options.columnListOnly) {
            for (const auto &word : nameSite.keywords)
              if (word == "DATE_TRUNC" || word == "STR2DATE")
                add(word, word + "()", "StarRocks partition expression", CompletionKind::Function, 115, word.size() + 1);
          }
        } else {
          bool matched = false;
          for (const auto &index : view.indexes) {
            stop();
            if (index.column == marker) { matched = true; break; }
          }
          if (!matched) continue;
          for (const auto &index : view.indexes) {
            stop();
            if (index.column != marker) assignedColumns.insert(key(index.column));
          }
        }
        const auto available = [&] {
          stop();
          if (listColumns.size() < options.maxCatalogEntries) return true;
          result.truncated = true;
          return false;
        };
        if (!ddl.columns.empty()) {
          for (const auto &column : ddl.columns) {
            if (!available()) break;
            listColumns.push_back(column);
          }
          for (const auto &comment : view.columnComments) {
            stop();
            if (comment.index < listColumns.size())
              listColumnComments.emplace(listColumns[comment.index], comment.text);
          }
        } else if (query.derivedTableDefinition) {
          for (const auto &column : query.derivedTableDefinition->columns) {
            if (!available()) break;
            if (!column.name.empty()) appendCatalogColumn(column);
          }
        } else {
          const auto &sourceQuery = program->queries.at(query.source - 1);
          for (const auto &projection : sourceQuery.projections) {
            if (!available()) break;
            const auto &expression = sourceQuery.expressions.at(projection.expression);
            if (!projection.alias.empty()) listColumns.push_back(projection.alias);
            else if (expression.kind == ExprKind::Name && !expression.name.empty())
              listColumns.push_back(expression.name.back());
          }
        }
        columnListDetail = "StarRocks materialized view output";
        expect = Expect::ColumnList;
        result.parsedScope = true;
        return true;
      }
    }
    // The user may still be typing the first key, before the closing
    // parenthesis or AS query exists. The parser has already captured the
    // explicit output list. Never infer missing columns from a global catalog.
    if (nameSite.olapOutputs.empty()) return false;
    for (const auto &column : nameSite.starRocksEarlierKeys) {
      stop();
      assignedColumns.insert(key(column));
    }
    listColumns = std::move(nameSite.olapOutputs);
    if (listColumns.size() > options.maxCatalogEntries) {
      listColumns.resize(options.maxCatalogEntries);
      result.truncated = true;
    }
    columnListDetail = nameSite.starRocksViewKey ? "StarRocks materialized view output" :
        isDorisGrammar(options.language.extension) ? "Doris / SelectDB table index column" : "StarRocks table index column";
    expect = Expect::ColumnList;
    return true;
  }

  bool vendorTableGrammar() {
    const auto extension = options.language.extension;
    const bool olap = isOlapExtension(extension), yugabyte = extension == SqlExtension::YugabyteDb;
    if ((!olap && !yugabyte) || before.size() < 5 || parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view text) { return wordAt(before, i, text); };
    const auto symbol = [&](std::size_t i, std::string_view text) {
      return i < before.size() && isSymbol(before[i], text);
    };
    if (!word(0, "CREATE")) return false;
    std::size_t i = word(1, "TEMP") || word(1, "TEMPORARY") || (yugabyte && word(1, "UNLOGGED")) ? 2 : 1;
    if (!word(i++, "TABLE")) return false;
    if (word(i, "IF") && word(i + 1, "NOT") && word(i + 2, "EXISTS")) i += 3;
    if (i >= before.size() || !ident(before[i++])) return false;
    while (symbol(i, ".")) {
      ++i;
      if (i >= before.size() || !ident(before[i++])) return false;
    }
    if (!symbol(i++, "(")) return false;
    std::size_t depth = 1;
    for (; i < before.size() && depth; ++i) {
      if ((i & 63u) == 0) stop();
      if (symbol(i, "(")) ++depth;
      else if (symbol(i, ")")) --depth;
    }
    if (depth) return false;
    const auto tail = i;
    const auto last = before.size() - 1;
    const auto offer = [&](std::vector<std::string> choices) {
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    if (olap) {
      const auto list = openColumnList();
      if (list && *list > tail && (word(*list - 1, "KEY") || word(*list - 1, "HASH") ||
          (word(*list - 1, "BY") && word(*list - 2, "ORDER")))) {
        // Parse up to, but not including, DISTRIBUTED BY HASH. This
        // retains a completed key declaration without inventing a bucket.
        const bool dorisHash = isDorisGrammar(extension) && *list >= tail + 3 &&
            word(*list - 3, "DISTRIBUTED") && word(*list - 2, "BY") && word(*list - 1, "HASH");
        const auto end = dorisHash ? *list - 3 : tail;
        const auto definition = compile(dialect, source.substr(base, before[end - 1].range.end - base),
                                        options.language, catalog, names);
        if (!definition->syntaxValid || definition->model.roots.size() != 1) return false;
        const auto &table = definition->model.queries.at(definition->model.roots.front() - 1);
        if (!table.ddl || table.ddl->object != ObjectKind::Table) return false;
        const auto &layout = table.ddl->olap;
        excludeEarlierListColumns(*list);
        if (dorisHash && layout && (layout->key == OlapKeyKind::Aggregate || layout->key == OlapKeyKind::Unique)) {
          listColumns = layout->keyColumns;
        } else if (isDorisGrammar(extension) && word(*list - 1, "KEY")) {
          // A key is a leading prefix in declaration order.
          const auto next = assignedColumns.size();
          if (next < table.ddl->definitions.size()) {
            const auto &column = table.ddl->definitions[next];
            if (!column.dorisRole || column.dorisRole->role == DorisColumnRole::Key)
              listColumns.push_back(column.name);
          }
        } else {
          for (const auto &column : table.ddl->definitions) listColumns.push_back(column.name);
        }
        columnListDetail = "column declared in this table";
        expect = Expect::ColumnList;
        return true;
      }
    }
    if (quotedPrefix) return false;
    const auto open = openColumnList();
    if (yugabyte && open && *open >= tail && (symbol(last, "(") || symbol(last, ","))) {
      const auto values = openingParenthesis(*open);
      if (values && *values >= tail + 3 && word(*values - 1, "VALUES") &&
          word(*values - 2, "AT") && (word(*values - 3, "SPLIT") ||
              (symbol(*values - 3, "(") && *values >= tail + 4 && word(*values - 4, "SPLIT")))) {
        punctuationCompletion = true;
        return offer({"MINVALUE", "MAXVALUE"});
      }
    }
    if (open) return false;
    // A CTAS query owns completions from its AS or SELECT, even after a closing parenthesis.
    for (std::size_t j = tail; j <= last; ++j) {
      if ((j & 63u) == 0) stop();
      if (word(j, "AS") || word(j, "SELECT")) return false;
    }
    if (yugabyte) {
      const bool afterDefinition = last == tail - 1;
      const bool afterSplit = last == tail && word(last, "SPLIT");
      const bool afterAt = last == tail + 1 && word(tail, "SPLIT") && word(last, "AT");
      const bool afterCount = last == tail + 2 && word(tail, "SPLIT") && word(tail + 1, "INTO") &&
                              before[last].kind == TokenKind::Number;
      if (!afterDefinition && !afterSplit && !afterAt && !afterCount) return false;
      const auto definition = compile(dialect, source.substr(base, before[tail - 1].range.end - base),
                                      options.language, catalog, names);
      if (!definition->syntaxValid || definition->model.roots.size() != 1) return false;
      const auto &table = definition->model.at(definition->model.roots.front() - 1);
      if (!table.ddl || table.ddl->temporary) return false;
      const bool range = table.ddl->yugabyteTableHasRangePrefix();
      if (afterDefinition) return offer({range ? "SPLIT AT VALUES" : "SPLIT INTO"});
      if (afterSplit) return offer({range ? "AT VALUES" : "INTO"});
      if (afterAt && range) return offer({"VALUES"});
      if (afterCount && !range) return offer({"TABLETS"});
      return false;
    }
    if (word(last, "DISTRIBUTED") || word(last, "ORDER")) return offer({"BY"});
    if (word(last, "BY") && word(last - 1, "DISTRIBUTED")) {
      for (auto j = tail; j < last - 1; ++j)
        if ((word(j, "UNIQUE") || word(j, "PRIMARY") || word(j, "AGGREGATE")) && word(j + 1, "KEY"))
          return offer({"HASH"});
      return offer({"HASH", "RANDOM"});
    }
    if ((word(last, "DUPLICATE") || word(last, "AGGREGATE") || word(last, "UNIQUE") ||
        (extension == SqlExtension::StarRocks && word(last, "PRIMARY"))))
      return offer({"KEY"});
    if (isDorisGrammar(extension) && word(last, "BUCKETS")) return offer({"AUTO"});

    const auto definition = compile(dialect, source.substr(base, before[last].range.end - base),
                                    options.language, catalog, names);
    if (!definition->syntaxValid || definition->model.roots.size() != 1) return false;
    const auto &table = definition->model.queries.at(definition->model.roots.front() - 1);
    if (!table.ddl || table.ddl->object != ObjectKind::Table) return false;
    const auto *layout = table.ddl->olap ? &*table.ddl->olap : nullptr;
    if (layout && !layout->properties.empty()) return false;
    std::vector<std::string> choices;
    if (!layout || layout->key == OlapKeyKind::Unspecified) {
      if (isDorisGrammar(extension) && std::any_of(table.ddl->definitions.begin(), table.ddl->definitions.end(),
            [](const auto &column) { return column.dorisRole && column.dorisRole->role != DorisColumnRole::Key; }))
        return offer({"AGGREGATE KEY"});
      choices = {"DUPLICATE KEY", "UNIQUE KEY", "AGGREGATE KEY"};
      if (extension == SqlExtension::StarRocks) choices.push_back("PRIMARY KEY");
    }
    if (!layout || layout->distribution == OlapDistribution::Unspecified) {
      choices.push_back("DISTRIBUTED BY");
    } else if (layout->distributionOrigin.end == before[last].range.end &&
               !layout->buckets && !layout->automaticBuckets) {
      choices.push_back("BUCKETS");
    }
    if ((!layout || layout->sortColumns.empty()) &&
        ((extension == SqlExtension::StarRocks && layout &&
          layout->distribution != OlapDistribution::Unspecified) ||
         (isDorisGrammar(extension) && layout && layout->key == OlapKeyKind::Unique &&
          layout->keyOrigin.end == before[last].range.end)))
      choices.push_back("ORDER BY");
    choices.push_back("PROPERTIES");
    return offer(std::move(choices));
  }

  bool distributionGrammar() {
    const bool tidb = dialect == Dialect::TiDB;
    const bool oceanBaseOracle = options.language.extension == SqlExtension::OceanBaseOracle;
    const bool tableGroups = hasFeatureGrammar({dialect, options.language.extension},
                                                SqlFeature::OceanBaseTableGroup);
    if ((!tidb && !tableGroups) || before.empty() ||
        quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i) {
      return i < before.size() && before[i].kind == TokenKind::Word ?
             fold(before[i].value) : std::string{};
    };
    const auto offer = [&](std::vector<std::string> choices) {
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto first = word(0), last = word(before.size() - 1);
    if (tableGroups && before.size() == 1 && (first == "ALTER" || first == "DROP"))
      add("TABLEGROUP", "TABLEGROUP ", "OceanBase table group", CompletionKind::Keyword, 145);
    if (before.size() < 2) return false;
    if (tidb && first == "ADMIN") {
      if (before.size() == 2 && last == "SHOW") return offer({"DDL"});
      if (before.size() == 3 && last == "DDL") return offer({"JOBS"});
      if (word(3) == "JOBS" &&
          (before.size() == 4 || (before.size() == 5 && before.back().kind == TokenKind::Number)))
        return offer({"WHERE"});
      return false;
    }
    const bool create = first == "CREATE", alter = first == "ALTER";
    if (!create && !alter) return false;
    if (tableGroups && word(1) == "TABLEGROUP" && before.size() > 2) {
      const bool sharding = featureStatus(dialect, options.language,
          SqlFeature::OceanBaseTableGroupSharding) == FeatureStatus::Available;
      if (alter && oceanBaseOracle && before.size() == 4 && last == "ADD")
        add("TABLE", "TABLE ", "optional keyword before table group members", CompletionKind::Keyword, 145);
      if (sharding && word(3) == "SHARDING" &&
          (before.size() == 4 || (before.size() == 5 && before.back().value == "="))) {
        std::vector<std::string> modes;
        for (const auto mode : oceanBaseTableGroupShardingModes)
          modes.push_back((last == "SHARDING" ? "= '" : "'") + std::string(mode) + "'");
        return offer(std::move(modes));
      }
      if (before.size() == 3 && ident(before.back())) {
        std::vector<std::string> choices;
        if (alter && oceanBaseOracle) choices.push_back("ADD");
        if (sharding) choices.push_back("SHARDING");
        if (!choices.empty()) return offer(std::move(choices));
      }
      return false;
    }
    if (!tidb && !tableGroups) return false;
    if (dialect == Dialect::OceanBase && create &&
        (word(1) == "INDEX" || (word(1) == "UNIQUE" && word(2) == "INDEX")) &&
        before.back().value == ")")
      return offer({"LOCAL", "GLOBAL"});
    if (word(1) != "TABLE" || before.size() < 3) return false;
    const bool ttl = featureStatus(dialect, options.language, SqlFeature::TiDbTtl) == FeatureStatus::Available;
    const bool jobInterval =
        featureStatus(dialect, options.language, SqlFeature::TiDbTtlJobInterval) == FeatureStatus::Available;
    if (alter && ttl && last == "REMOVE" && (before.size() == 4 || before.size() == 6))
      return offer({"TTL"});
    if (last == "PLACEMENT" && tidb) return offer({"POLICY"});
    if (last == "SET" && !tidb && alter) return offer({"TABLEGROUP"});
    if (alter && (before.size() == 3 ||
        (before.size() == 5 && before[3].value == ".")) && ident(before.back())) {
      if (!tidb) return offer({"SET TABLEGROUP", "ADD", "DROP", "MODIFY", "RENAME"});
      std::vector<std::string> choices{"PLACEMENT POLICY", "SHARD_ROW_ID_BITS", "AUTO_RANDOM_BASE", "ADD", "DROP", "MODIFY", "RENAME"};
      if (ttl) choices.insert(choices.end(), {"TTL", "TTL_ENABLE", "REMOVE TTL"});
      if (jobInterval) choices.emplace_back("TTL_JOB_INTERVAL");
      if (featureStatus(dialect, options.language, SqlFeature::MySqlOnlineDdl) == FeatureStatus::Available)
        choices.insert(choices.end(), {"ALGORITHM", "LOCK"});
      return offer(std::move(choices));
    }
    if (!create) return false;

    std::vector<std::size_t> opens;
    std::optional<std::size_t> closed;
    for (std::size_t i = 2; i < before.size(); ++i) {
      if (before[i].kind != TokenKind::Symbol) continue;
      if (before[i].value == "(") opens.push_back(i);
      if (before[i].value == ")" && !opens.empty()) {
        if (i + 1 == before.size()) closed = opens.back();
        opens.pop_back();
      }
    }
    if (closed && opens.empty()) {
      if (!tidb) return offer({"TABLEGROUP", "PARTITION BY", "AS"});
      std::vector<std::string> choices{"PLACEMENT POLICY", "SHARD_ROW_ID_BITS", "PRE_SPLIT_REGIONS",
                                       "AUTO_RANDOM_BASE", "ENGINE", "PARTITION BY", "AS"};
      if (ttl) choices.emplace_back("TTL");
      return offer(std::move(choices));
    }
    if (tidb && opens.size() == 1) {
      const auto key = closed ? *closed : before.size();
      if (key >= 2 && word(key - 2) == "PRIMARY" && word(key - 1) == "KEY")
        return offer({"CLUSTERED", "NONCLUSTERED", "AUTO_RANDOM"});
      if (last == "BIGINT" || last == "INT8" || last == "UNSIGNED")
        return offer({"AUTO_RANDOM", "PRIMARY KEY", "NOT NULL", "DEFAULT"});
    }
    return false;
  }

  bool inspectionGrammar() {
    if (!mysql(dialect) || before.empty()) return false;
    auto word = [&](std::size_t i) { return i < before.size() && before[i].kind == TokenKind::Word ? fold(before[i].value) : std::string{}; };
    auto keywords = [&](std::vector<std::string> words) {
      inspectionWords = std::move(words); expect = Expect::InspectionKeyword; return true;
    };
    auto database = [&] { objectKind=CatalogObjectKind::Database; expect=Expect::CatalogObject; return true; };
    const auto first=word(0);
    if (first == "DESCRIBE" || first == "DESC" || first == "EXPLAIN") {
      if (names.olapCatalogs) {
        const auto extension = options.language.extension;
        const auto *mode = detail::olapExplainOption(word(1), extension);
        const bool ambiguous = first != "EXPLAIN";
        if (before.size() == 1 && !quotedPrefix && !parameterPrefix) {
          for (const auto &candidate : detail::olapExplainOptions) {
            if (!candidate.available(extension)) continue;
            std::string phrase = candidate.word;
            if (candidate.requiresPlan(extension)) phrase += " PLAN";
            add(phrase, phrase + " ", candidate.mode == OlapExplainMode::Analyze ?
                "执行并分析语句" : "执行计划", CompletionKind::Keyword, 145);
          }
        }
        std::size_t queryStart = 1;
        if (mode) {
          ++queryStart;
          if (mode->requiresPlan(extension)) {
            if (queryStart == before.size()) return keywords({"PLAN"});
            if (word(queryStart) == "PLAN") ++queryStart;
            else if (!ambiguous) return keywords({});
          }
          if (mode->acceptsProcess(extension) && word(queryStart) == "PROCESS") ++queryStart;
        }
        if (queryStart == before.size() && !quotedPrefix && !parameterPrefix) {
          std::vector<std::string> choices{"SELECT", "WITH", "INSERT INTO"};
          if (!mode || mode->mode != OlapExplainMode::Analyze)
            choices.insert(choices.end(), {"UPDATE", "DELETE FROM"});
          if (mode && mode->acceptsProcess(extension) && word(queryStart - 1) == "PLAN")
            choices.emplace_back("PROCESS");
          if (!ambiguous || mode) return keywords(std::move(choices));
          for (const auto &choice : choices)
            add(choice, choice + " ", "执行计划", CompletionKind::Keyword, 130);
        }
        // Once a statement begins, leave name resolution to its own
        // query scope. In DESC t [ALL], t still belongs to the catalog.
        if (!ambiguous || word(queryStart) == "SELECT" || word(queryStart) == "WITH" ||
            word(queryStart) == "INSERT" || word(queryStart) == "UPDATE" ||
            word(queryStart) == "DELETE" || (queryStart < before.size() && isSymbol(before[queryStart], "(")))
          return false;
        if (before.size() == 1 || isSymbol(before.back(), ".")) {
          if (qualifier.size() > 2) return keywords({});
          expect = Expect::Relation;
          return true;
        }
        if (before.size() > 6 || before.size() % 2 != 0) return keywords({});
        for (std::size_t i = 1; i < before.size(); ++i)
          if (i % 2 ? !ident(before[i]) : !isSymbol(before[i], ".")) return keywords({});
        return keywords({"ALL"});
      }
      if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
          before.size() == 1) {
        for (const std::string choice : {"FORMAT", "FOR CONNECTION", "SELECT", "TABLE",
                                         "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"})
          add(choice, choice + (choice == "FORMAT" ? " = " : " "),
              "MySQL query plan", CompletionKind::Keyword, 140);
        if (options.language.mySqlAtLeast(8, 0, 18))
          add("ANALYZE", "ANALYZE ", "execute and analyze the query", CompletionKind::Keyword, 140);
      }
      if (nameSite.kind == NameCompletionKind::TableColumn ||
          nameSite.kind == NameCompletionKind::Relation)
        return false; // Keep the parser's role for the table or the optional column.
      if (first == "EXPLAIN" && before.size() > 1) return false;
      return keywords({});
    }
    const bool star = options.language.extension == SqlExtension::StarRocks;
    const bool doris = isDorisGrammar(options.language.extension);
    if (first == "SHOW" && doris && word(1) == "INVERTED") {
      if (before.size() > 3 || (before.size() == 3 && word(2) != "INDEX")) return keywords({});
      std::vector<std::string> choices;
      for (const auto &policy : detail::dorisIndexPolicies)
        if (detail::dorisPolicyAvailable(options.language, policy.listing))
          choices.push_back(std::string(before.size() == 2 ? "INDEX " : "") + policy.keyword);
      return keywords(std::move(choices));
    }
    if (first == "SHOW" && doris) {
      const auto baseTable = [&](std::size_t start) {
        // A completed target has no trailing clauses. After a dot, keep
        // catalog.db.t completion limited to base tables.
        const auto length = before.size() - start;
        if (length > 4 || length % 2) return keywords({});
        for (std::size_t i = start; i < before.size(); i += 2)
          if (!ident(before[i]) || !isSymbol(before[i + 1], ".")) return keywords({});
        if (qualifier.size() != length / 2) return keywords({});
        objectKind = CatalogObjectKind::Table;
        expect = Expect::CatalogObject;
        return true;
      };
      if (word(1) == "BRIEF") {
        if (before.size() == 2) return keywords({"CREATE TABLE"});
        if (word(2) != "CREATE") return keywords({});
        if (before.size() == 3) return keywords({"TABLE"});
        return word(3) == "TABLE" ? baseTable(4) : keywords({});
      }
      if (word(1) == "CREATE" && word(2) == "MATERIALIZED" && word(3) == "VIEW" &&
          before.size() >= 5 && ident(before[4])) {
        if (before.size() == 5) return keywords({"ON"});
        if (word(5) == "ON") return baseTable(6);
      }
    }
    if (first == "SHOW" && doris && word(1) == "CATALOG")
      return before.size() == 2 ? olapNamespaceCandidates(true, false) : keywords({});
    if (first == "SHOW" && names.olapCatalogs && word(1) == "TEMPORARY" && before.size() == 2)
      return keywords({"PARTITIONS"});
    const bool buildJobs = doris && word(1) == "BUILD";
    const bool materialized = star && word(1) == "MATERIALIZED";
    const bool partitions = word(1) == "PARTITIONS" || (word(1) == "TEMPORARY" && word(2) == "PARTITIONS");
    const auto relationHead = word(1) == "FULL" ? 2u : 1u;
    const auto verb = word(relationHead);
    const bool olapColumns = verb == "COLUMNS" || verb == "FIELDS";
    const bool olapIndexes = relationHead == 1 && (verb == "INDEX" || verb == "INDEXES" ||
                                                    verb == "KEY" || verb == "KEYS");
    const bool fullTables = word(1) == "FULL" && word(2) == "TABLES";
    const bool tableStatus = star && word(1) == "TABLE" && word(2) == "STATUS";
    if (first == "SHOW" && names.olapCatalogs &&
        (materialized || fullTables || tableStatus || olapColumns || olapIndexes || word(1) == "TABLES" ||
         word(1) == "DATABASES" || word(1) == "SCHEMAS" || word(1) == "CATALOGS" ||
         word(1) == "ALTER" || buildJobs || partitions)) {
      const bool jobs = buildJobs || word(1) == "ALTER";
      const bool sortable = star || partitions || jobs;
      if (buildJobs && before.size() == 2) return keywords({"INDEX"});
      if (jobs && before.size() == 2) {
        if (star) return keywords({"MATERIALIZED VIEW", "TABLE COLUMN", "TABLE ROLLUP", "TABLE OPTIMIZE"});
        return keywords({"TABLE COLUMN", "TABLE ROLLUP", "TABLE MATERIALIZED VIEW"});
      }
      ModelInspection show;
      std::size_t i = 2;
      if (buildJobs) {
        if (word(2) != "INDEX") return keywords({});
        show.kind = InspectionKind::DorisIndexBuildJobs;
        i = 3;
      } else if (jobs && word(2) == "TABLE") {
        if (before.size() == 3) return keywords({"COLUMN", "ROLLUP", star ? "OPTIMIZE" : "MATERIALIZED VIEW"});
        i = 4;
        if (word(3) == "COLUMN") show.kind = InspectionKind::OlapColumnJobs;
        else if (word(3) == "ROLLUP") show.kind = InspectionKind::OlapRollupJobs;
        else if (star && word(3) == "OPTIMIZE") show.kind = InspectionKind::StarRocksOptimizeJobs;
        else if (doris && word(3) == "MATERIALIZED") {
          if (before.size() == 4) return keywords({"VIEW"});
          if (word(4) != "VIEW") return keywords({});
          show.kind = InspectionKind::DorisMaterializedViewJobs;
          ++i;
        } else return keywords({});
      } else if (olapColumns || olapIndexes || partitions) {
        if (partitions) {
          const bool temporary = word(1) == "TEMPORARY";
          show.kind = temporary ? InspectionKind::OlapTemporaryPartitions : InspectionKind::OlapPartitions;
          i = temporary ? 3 : 2;
        } else {
          show.kind = olapColumns ? InspectionKind::Columns : InspectionKind::Indexes;
          show.full = relationHead == 2;
          i = relationHead + 1;
        }
        if (i == before.size()) {
          if (partitions) return keywords({"FROM"});
          return keywords({"FROM", "IN"});
        }
        if (word(i) != "FROM" && (partitions || word(i) != "IN")) return keywords({});
        ++i;
        for (;;) {
          if (i == before.size()) {
            expect = Expect::Relation;
            return true;
          }
          if (!ident(before[i])) return keywords({});
          show.target.emplace_back(before[i++].value);
          if (i == before.size() || !isSymbol(before[i], ".")) break;
          if (show.target.size() >= 3) return keywords({});
          ++i;
        }
      } else if (materialized || jobs) {
        if (!star) return keywords({});
        const std::size_t head = jobs ? 2 : 1;
        if (word(head) != "MATERIALIZED") return false;
        if (before.size() == head + 1) return keywords({jobs ? "VIEW" : "VIEWS"});
        if (word(head + 1) != (jobs ? "VIEW" : "VIEWS")) return false;
        i = head + 2;
        show.kind = jobs ? InspectionKind::StarRocksMaterializedViewJobs : InspectionKind::StarRocksMaterializedViews;
      } else if (word(1) == "CATALOGS") show.kind = InspectionKind::Catalogs;
      else if (word(1) == "DATABASES" || word(1) == "SCHEMAS") show.kind = InspectionKind::Databases;
      else {
        show.kind = tableStatus ? InspectionKind::TableStatus : InspectionKind::Tables;
        show.full = fullTables;
        if (fullTables || tableStatus) ++i;
      }
      std::vector<std::string> choices;
      if (!partitions && show.kind != InspectionKind::Catalogs && show.target.size() < 3) {
        if (word(i) == "FROM" || word(i) == "IN") {
          const bool catalogOnly = show.kind == InspectionKind::Databases;
          if (catalogOnly && doris && word(i) != "FROM") return keywords({});
          if (++i == before.size()) return olapNamespaceCandidates(catalogOnly, false, !buildJobs);
          if (!ident(before[i])) return false;
          const auto &firstName = before[i++].value;
          if (i < before.size() && isSymbol(before[i], ".")) {
            if (catalogOnly || buildJobs) return keywords({});
            if (++i == before.size()) return olapNamespaceCandidates(false, true);
            if (!ident(before[i])) return false;
            if (olapColumns || olapIndexes) {
              show.catalog = firstName;
              show.database = before[i++].value;
            } else show.target = {firstName, before[i++].value};
          } else if (catalogOnly) show.target.push_back(firstName);
          else show.database = firstName;
        } else {
          choices.emplace_back("FROM");
          if (!doris || show.kind != InspectionKind::Databases) choices.emplace_back("IN");
        }
      }
      if (olapIndexes && detail::dorisIndexListingNoFilter(options.language))
        return keywords(i == before.size() ? std::move(choices) : std::vector<std::string>{});
      const bool pattern = !jobs && !olapIndexes && !partitions;
      if (pattern && word(i) == "LIKE") {
        if (++i == before.size()) return keywords({});
        if (before[i++].kind != TokenKind::String) return false;
        if (!star) return keywords({});
        choices.clear();
      } else if (pattern) choices.emplace_back("LIKE");
      if (i == before.size()) {
        choices.emplace_back("WHERE");
        if (sortable) choices.insert(choices.end(), {"ORDER BY", "LIMIT"});
        return keywords(std::move(choices));
      }
      if (!sortable && word(i) != "WHERE") return keywords({});
      // Use inspection metadata even when a trailing comma or unfinished
      // filter prevents a complete parse. Never fall back to user tables.
      const auto last = word(before.size() - 1);
      if (word(i) != "ORDER" && word(i) != "WHERE" && word(i) != "LIMIT") return false;
      // Commas in a nested function or LIMIT offset,count do not open
      // another sort key. A filter may itself precede ORDER BY.
      bool ordered = false;
      std::size_t depth = 0;
      for (auto j = i; j < before.size(); ++j) {
        stop();
        if (isSymbol(before[j], "(")) ++depth;
        else if (isSymbol(before[j], ")")) {
          if (!depth) return false;
          --depth;
        } else if (!depth) {
          if (word(j) == "ORDER") ordered = true;
          if (word(j) == "LIMIT") {
            if (j + 2 == before.size() && before.back().kind == TokenKind::Number)
              return keywords({"OFFSET"});
            return keywords({});
          }
        }
      }
      if (depth) return false;
      if (buildJobs && !ordered && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
        const auto size = before.size();
        if (size >= 3 && isSymbol(before.back(), "=") && ident(before[size - 2]) &&
            fold(before[size - 2].value) == "STATE") {
          expect = Expect::FixedKeywords;
          punctuationCompletion = true;
          for (const std::string state : {"PENDING", "WAITING_TXN", "RUNNING", "FINISHED", "CANCELLED"})
            add(state, "'" + state + "'", "索引构建任务状态", CompletionKind::Snippet, 150);
          return true;
        }
        if (before.back().kind == TokenKind::String) return keywords({"AND", "ORDER BY", "LIMIT"});
      }
      if (buildJobs && !ordered && last == "OR") return keywords({});
      if (last == "ORDER") return keywords({"BY"});
      if (!parameterPrefix && qualifier.empty() && (last == "WHERE" || last == "AND" || last == "OR" ||
          (last == "BY" && word(before.size() - 2) == "ORDER") ||
          (isSymbol(before.back(), ",") && ordered))) {
        const auto output = inspectionOutput(show, names, options.language);
        for (const auto &column : output.columns) {
          stop();
          if (buildJobs) {
            if (!ordered && !dorisBuildFilterColumn(fold(column.name))) continue;
          } else if (jobs && column.name != "TableName" && column.name != "CreateTime" &&
                     column.name != "FinishTime" && column.name != "FinishedTime" && column.name != "State") continue;
          if (listColumns.size() >= options.maxCatalogEntries) { result.truncated = true; break; }
          appendCatalogColumn(column);
        }
        columnListDetail = std::string("SHOW ") + inspectionKindName(show.kind);
        expect = Expect::ColumnList;
        return true;
      }
      return false;
    }
    if (first != "SHOW") return false;
    for (const auto &token : before) if (token.kind==TokenKind::Word && fold(token.value)=="WHERE") return false;
    std::size_t head=1;
    while (head<before.size() && (word(head)=="EXTENDED" || word(head)=="FULL" || word(head)=="GLOBAL" || word(head)=="SESSION")) ++head;
    const bool diagnostics = head == 1 && (dialect == Dialect::MySQL || dialect == Dialect::MariaDB);
    const bool replication = dialect == Dialect::MySQL && options.language.extension == SqlExtension::None && head == 1;
    const bool legacyReplication = replication && (!options.language.mySqlVersion || !options.language.mySqlAtLeast(8, 4));
    const bool modernReplication = replication && options.language.mySqlAtLeast(8, 0, 22);
    const bool modernLogStatus = replication && options.language.mySqlAtLeast(8, 2);
    if (head==before.size()) {
      if (word(head-1)=="GLOBAL" || word(head-1)=="SESSION") return keywords({"VARIABLES","STATUS"});
      if (word(head-1)=="FULL") return keywords({"TABLES","COLUMNS","FIELDS","PROCESSLIST"});
      if (word(head-1)=="EXTENDED") {
        if (names.olapCatalogs) return keywords({});
        return keywords({"FULL","TABLES","COLUMNS","FIELDS","INDEX"});
      }
      std::vector<std::string> words{"DATABASES","SCHEMAS","TABLES","COLUMNS","FIELDS","INDEX","INDEXES","KEYS","TABLE STATUS","VARIABLES","STATUS","PROCESSLIST","CREATE","FULL","EXTENDED","GLOBAL","SESSION"};
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseShowTableGroups))
        words.push_back("TABLEGROUPS");
      if (names.olapCatalogs) {
        words.erase(std::remove(words.begin(), words.end(), "EXTENDED"), words.end());
        words.insert(words.end(), {"CATALOGS", "PARTITIONS", "TEMPORARY PARTITIONS"});
      }
      if (doris) for (const auto &policy : detail::dorisIndexPolicies)
        if (detail::dorisPolicyAvailable(options.language, policy.listing)) words.emplace_back(policy.show);
      if (doris) words.insert(words.end(), {"CATALOG", "BUILD INDEX", "BRIEF CREATE TABLE", "ALTER TABLE COLUMN", "ALTER TABLE ROLLUP",
                                            "ALTER TABLE MATERIALIZED VIEW"});
      if (options.language.extension == SqlExtension::StarRocks)
        words.insert(words.end(), {"MATERIALIZED VIEWS", "ALTER MATERIALIZED VIEW",
                                   "ALTER TABLE COLUMN", "ALTER TABLE ROLLUP", "ALTER TABLE OPTIMIZE"});
      if (diagnostics) words.insert(words.end(), {"WARNINGS", "ERRORS", "COUNT(*)"});
      if (replication) words.push_back("BINARY LOGS");
      if (modernReplication) words.insert(words.end(), {"REPLICA STATUS", "REPLICAS"});
      if (modernLogStatus) words.push_back("BINARY LOG STATUS");
      if (legacyReplication) words.insert(words.end(), {"SLAVE STATUS", "SLAVE HOSTS", "MASTER STATUS", "MASTER LOGS"});
      return keywords(std::move(words));
    }
    const auto kind=word(head), last=word(before.size()-1);
    if (diagnostics && (kind == "WARNINGS" || kind == "ERRORS")) {
      if (before.size() == head + 1) return keywords({"LIMIT"});
      if (before.size() == head + 3 && word(head + 1) == "LIMIT" && before.back().kind == TokenKind::Number)
        return keywords({"OFFSET"});
      return keywords({});
    }
    if (diagnostics && kind == "COUNT") {
      const bool count = before.size() == head + 4 && before[head + 1].value == "(" &&
          before[head + 2].value == "*" && before[head + 3].value == ")";
      return keywords(count ? std::vector<std::string>{"WARNINGS", "ERRORS"} : std::vector<std::string>{});
    }
    if (replication) {
      const bool replicaStatus = (kind == "REPLICA" && modernReplication) || (kind == "SLAVE" && legacyReplication);
      if (replicaStatus) {
        if (before.size() == head + 1) return kind == "SLAVE" ? keywords({"STATUS", "HOSTS"}) : keywords({"STATUS"});
        if (word(head + 1) == "STATUS" && before.size() == head + 2) return keywords({"FOR CHANNEL"});
        if (word(head + 1) == "STATUS" && word(head + 2) == "FOR" && before.size() == head + 3) return keywords({"CHANNEL"});
        return keywords({});
      }
      if (kind == "MASTER" && legacyReplication && before.size() == head + 1) return keywords({"STATUS", "LOGS"});
      if (kind == "BINARY" && before.size() == head + 1)
        return modernLogStatus ? keywords({"LOG STATUS", "LOGS"}) : keywords({"LOGS"});
      if (kind == "BINARY" && word(head + 1) == "LOG" && modernLogStatus && before.size() == head + 2) return keywords({"STATUS"});
    }
    if (kind=="CREATE") {
      if (head != 1) return keywords({});
      const bool materialized = isOlapExtension(options.language.extension);
      const bool sequence = featureStatus(dialect, options.language, SqlFeature::MariaDbSequences) == FeatureStatus::Available;
      if (head+1==before.size()) {
        if (dialect == Dialect::TiDB) return keywords({"TABLE","VIEW","DATABASE","SCHEMA"});
        if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseShowTableGroups))
          return keywords({"TABLE","VIEW","DATABASE","SCHEMA","FUNCTION","PROCEDURE","TRIGGER","EVENT","TABLEGROUP"});
        std::vector<std::string> objects{"TABLE","VIEW","DATABASE","SCHEMA","FUNCTION","PROCEDURE","TRIGGER","EVENT"};
        if (sequence) objects.emplace_back("SEQUENCE");
        if (materialized) objects = {"TABLE", "VIEW", "MATERIALIZED VIEW", "DATABASE", "SCHEMA", "CATALOG"};
        if (doris) objects.insert(objects.end(), {"FUNCTION", "GLOBAL FUNCTION", "SESSION FUNCTION",
                                                 "LOCAL FUNCTION", "PROCEDURE"});
        return keywords(std::move(objects));
      }
      if (materialized && word(head + 1) == "MATERIALIZED") {
        if (head + 2 == before.size()) return keywords({"VIEW"});
        // The parser owns the target name and its optional database qualifier.
        if (nameSite.kind == NameCompletionKind::MaterializedView) return false;
        return keywords({});
      }
      const auto object = word(head + 1);
      const auto target = head + 2;
      if (names.olapCatalogs) {
        if (object == "CATALOG")
          return before.size() == target ? olapNamespaceCandidates(true, false) : keywords({});
        if (object == "DATABASE" || object == "SCHEMA") {
          if (before.size() == target) return olapNamespaceCandidates(false, false, !star);
          if (!star && before.size() == target + 2 && ident(before[target]) && isSymbol(before.back(), "."))
            return olapNamespaceCandidates(false, true);
          return keywords({});
        }
        if ((object == "TABLE" || object == "VIEW" || (doris && object == "PROCEDURE")) &&
            before.size() == target + 4 &&
            ident(before[target]) && isSymbol(before[target + 1], ".") &&
            ident(before[target + 2]) && isSymbol(before.back(), ".")) return false;
      }
      if (object == "DATABASE" || object == "SCHEMA") {
        if (before.size() == target) {
          if (!quotedPrefix && !parameterPrefix && !followingDot)
            add("IF NOT EXISTS", "IF NOT EXISTS ", "database name guard", CompletionKind::Keyword, 120);
          return database();
        }
        if (word(target) != "IF") return keywords({});
        if (before.size() == target + 1) return keywords({"NOT EXISTS"});
        if (word(target + 1) != "NOT") return keywords({});
        if (before.size() == target + 2) return keywords({"EXISTS"});
        if (before.size() == target + 3 && word(target + 2) == "EXISTS") return database();
        return keywords({});
      }
      // Only [database.]object is legal here. A completed name has no continuation.
      if (before.size() != target &&
          !(before.size() == target + 2 && ident(before[target]) && isSymbol(before.back(), ".")))
        return keywords({});
      if (object == "TABLE" || object == "VIEW") return false;
      if (dialect == Dialect::TiDB) return keywords({});
      if (object == "FUNCTION" || object == "PROCEDURE" || (sequence && object == "SEQUENCE"))
        return false;
      if (object != "TRIGGER" && object != "EVENT") return keywords({});
      objectKind = object == "TRIGGER" ? CatalogObjectKind::Trigger : CatalogObjectKind::Event;
      expect = Expect::CatalogObject;
      return true;
    }
    if (kind=="TABLE" && head+1==before.size()) return keywords({"STATUS"});
    const bool tables=kind=="TABLES" || kind=="TABLE";
    const bool columns=kind=="COLUMNS" || kind=="FIELDS";
    const bool indexes=kind=="INDEX" || kind=="INDEXES" || kind=="KEYS";
    if(columns || indexes) {
      std::size_t from=head+1;
      if(from==before.size())return keywords({"FROM","IN"});
      if(word(from)!="FROM" && word(from)!="IN")return keywords({});
      const auto start=++from;
      if(from==before.size()){expect=Expect::Relation;return true;}
      // Read only the qualified target's token shape; no network or execution.
      if(ident(before[from]))++from;
      while(from+1<before.size() && before[from].value=="." && ident(before[from+1]))from+=2;
      if(from<before.size() && before[from].value=="." && from+1==before.size()) {expect=Expect::Relation;return true;}
      if(from==before.size() && start<from)return keywords(indexes?std::vector<std::string>{"FROM","IN","WHERE"}:std::vector<std::string>{"FROM","IN","LIKE","WHERE"});
      if(from<before.size() && (word(from)=="FROM" || word(from)=="IN")) {
        if(from+1==before.size())return database();
        return keywords(indexes?std::vector<std::string>{"WHERE"}:std::vector<std::string>{"LIKE","WHERE"});
      }
      return keywords({});
    }
    if(tables && (last=="FROM" || last=="IN"))return database();
    if(kind=="PROCESSLIST")return keywords({});
    if(tables)return keywords({"FROM","IN","LIKE","WHERE"});
    if(kind=="DATABASES" || kind=="SCHEMAS" || kind=="VARIABLES" || kind=="STATUS")return keywords({"LIKE","WHERE"});
    return keywords({});
  }
  bool loadableFunctionGrammar() {
    if ((dialect!=Dialect::MySQL && dialect!=Dialect::MariaDB) || quotedPrefix ||
        parameterPrefix || !qualifier.empty()) return false;
    const auto word=[&](std::size_t i,std::string_view value) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==value;
    };
    if (!word(0,"CREATE")) return false;
    const auto choices=[&](std::vector<std::string> values) {
      keywordChoices=std::move(values);
      expect=Expect::FixedKeywords;
      return true;
    };
    const auto typed=fold(prefix);
    const bool replace=dialect==Dialect::MariaDB && word(1,"OR") && word(2,"REPLACE");
    std::size_t at=replace?3:1;
    if (at==before.size() && typed.size()>=2 && std::string_view("AGGREGATE").find(typed)==0)
      return choices({"AGGREGATE FUNCTION"});
    const bool aggregate=word(at,"AGGREGATE");
    if (aggregate && ++at==before.size()) return choices({"FUNCTION"});
    if (!word(at++,"FUNCTION")) return false;
    if (aggregate && !replace && at==before.size()) return choices({"IF NOT EXISTS"});
    if (word(at,"IF")) {
      ++at;
      if (aggregate && at==before.size()) return choices({"NOT EXISTS"});
      if (!word(at++,"NOT")) return false;
      if (aggregate && at==before.size()) return choices({"EXISTS"});
      if (!word(at++,"EXISTS")) return false;
    }
    if (at>=before.size() || !ident(before[at++])) return false;
    if (at==before.size()) {
      if (aggregate || (!typed.empty() && std::string_view("RETURNS").find(typed)==0))
        return choices({"RETURNS"});
      return false;
    }
    if (!word(at++,"RETURNS")) return false;
    if (at==before.size()) return choices({"STRING","INTEGER","REAL","DECIMAL"});
    if (!word(at,"STRING") && !word(at,"INTEGER") && !word(at,"INT") &&
        !word(at,"REAL") && !word(at,"DECIMAL")) return false;
    if (++at==before.size()) return choices({"SONAME"});
    return word(at,"SONAME") && choices({});
  }
  bool mysqlViewHeaderGrammar() {
    if (dialect != Dialect::MySQL && dialect != Dialect::MariaDB) return false;
    const auto word = [&](std::size_t i, std::string_view text) {
      return i < before.size() && before[i].kind == TokenKind::Word && fold(before[i].value) == text;
    };
    const auto symbol = [&](std::size_t i, std::string_view text) {
      return i < before.size() && before[i].kind == TokenKind::Symbol && before[i].value == text;
    };
    if (!word(0,"CREATE")) return false;
    std::size_t at = word(1,"OR") && word(2,"REPLACE") ? 3 : 1;
    if (!word(at,"ALGORITHM") && !word(at,"DEFINER") && !word(at,"SQL")) return false;
    const auto choices = [&](std::vector<std::string> items) {
      keywordChoices = std::move(items);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto equals = [&] { return choices({"="}); };
    const bool algorithm = word(at,"ALGORITHM");
    if (algorithm) {
      if (++at == before.size()) return equals();
      if (!symbol(at++,"=")) return false;
      if (at == before.size()) return choices({"MERGE","TEMPTABLE","UNDEFINED"});
      if (!word(at,"MERGE") && !word(at,"TEMPTABLE") && !word(at,"UNDEFINED")) return false;
      if (++at == before.size()) return choices({"DEFINER","SQL SECURITY","VIEW"});
    }
    if (word(at,"DEFINER")) {
      if (++at == before.size()) return equals();
      if (!symbol(at++,"=")) return false;
      if (at == before.size()) return choices({"CURRENT_USER"});
      if (word(at,"CURRENT_USER")) {
        ++at;
        if (symbol(at,"(")) {
          if (!symbol(at + 1,")")) return false;
          at += 2;
        }
      } else {
        const auto accountPart = [&](std::size_t i) {
          return i < before.size() && (ident(before[i]) || before[i].kind == TokenKind::String);
        };
        if (!accountPart(at++)) return false;
        if (symbol(at,"@")) {
          if (!accountPart(++at)) return choices({});
          ++at;
        }
      }
      if (at == before.size()) {
        auto items = std::vector<std::string>{"SQL SECURITY","VIEW"};
        if (!algorithm) items.insert(items.end(),{"FUNCTION","PROCEDURE","TRIGGER"});
        return choices(std::move(items));
      }
    }
    if (word(at,"SQL")) {
      if (++at == before.size()) return choices({"SECURITY"});
      if (!word(at++,"SECURITY")) return false;
      if (at == before.size()) return choices({"DEFINER","INVOKER"});
      if (!word(at,"DEFINER") && !word(at,"INVOKER")) return false;
      if (++at == before.size()) return choices({"VIEW"});
    }
    if (word(at,"VIEW") && at + 1 + qualifier.size() * 2 == before.size()) {
      expect = Expect::ObjectDeclaration;
      return true;
    }
    return false;
  }
  bool privilegeGrammar() {
    const bool pg = dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension);
    const bool ms = dialect == Dialect::SQLServer;
    const bool oracle = dialect == Dialect::Oracle;
    const bool my = dialect == Dialect::MySQL || dialect == Dialect::MariaDB;
    if (!pg && !ms && !oracle && !my) return false;
    const bool grant = wordAt(before, 0, "GRANT");
    if (!grant && !wordAt(before, 0, "REVOKE") && !(ms && wordAt(before, 0, "DENY"))) return false;
    const auto recipient = grant || wordAt(before, 0, "DENY") ? "TO" : "FROM";
    const auto end = result.replacement.begin;

    // Keep the suffix of this statement: the relation after ON identifies the
    // columns of a privilege list even when the caret is before ON.
    std::vector<const Token *> command;
    std::optional<std::size_t> on, principals;
    std::size_t depth = 0;
    bool executeOnly = false, relationPermission = false, selectPermission = false;
    for (const auto &token : tokens) {
      if (token.kind == TokenKind::Comment) continue;
      if (token.kind == TokenKind::End || isSymbol(token, ";")) break;
      if ((command.size() & 63u) == 0) stop();
      const auto word = token.kind == TokenKind::Word ? fold(token.value) : std::string{};
      if (!depth && !principals) {
        if (on && (word == recipient || (ms && word == "TO"))) principals = command.size();
        else if (!on && word == "ON") on = command.size();
        else if (!on && token.range.end <= end) {
          executeOnly |= word == "EXECUTE" || (ms && word == "EXEC");
          selectPermission |= word == "SELECT";
          relationPermission |= word == "SELECT" || word == "INSERT" || word == "UPDATE" ||
              word == "DELETE" || word == "REFERENCES" || word == "TRUNCATE";
        }
      }
      if (isSymbol(token, "(")) ++depth;
      else if (depth && isSymbol(token, ")")) --depth;
      command.push_back(&token);
    }
    if (!on) return false;
    if (principals && command[*principals]->range.begin < end) {
      expect = Expect::FixedKeywords;
      return true;
    }
    const auto isWord = [&](std::size_t i, std::string_view value) {
      return i < command.size() && command[i]->kind == TokenKind::Word && fold(command[i]->value) == value;
    };
    const auto isMark = [&](std::size_t i, std::string_view value) {
      return i < command.size() && isSymbol(*command[i], value);
    };
    auto target = *on + 1;
    std::vector<CatalogObjectKind> kinds;
    const auto setKind = [&](CatalogObjectKind kind) {
      kinds = {kind};
      ++target;
    };
    if (pg && isWord(target, "ALL") && (isWord(target + 1, "TABLES") ||
        isWord(target + 1, "SEQUENCES") || isWord(target + 1, "FUNCTIONS") ||
        isWord(target + 1, "PROCEDURES") || isWord(target + 1, "ROUTINES")) &&
        isWord(target + 2, "IN") && isWord(target + 3, "SCHEMA")) {
      kinds = {CatalogObjectKind::Schema};
      target += 4;
    } else if (ms && isMark(target + 1, "::")) {
      if (isWord(target, "SCHEMA")) kinds = {CatalogObjectKind::Schema};
      else if (isWord(target, "TYPE")) kinds = {CatalogObjectKind::Type};
      else if (isWord(target, "DATABASE")) kinds = {CatalogObjectKind::Database};
      else if (!isWord(target, "OBJECT")) return false;
      target += 2;
    } else if ((pg || my) && isWord(target, "FUNCTION")) setKind(CatalogObjectKind::Function);
    else if ((pg || my) && isWord(target, "PROCEDURE")) setKind(CatalogObjectKind::Procedure);
    else if (pg && isWord(target, "ROUTINE")) {
      kinds = {CatalogObjectKind::Function, CatalogObjectKind::Procedure};
      ++target;
    } else if (pg && isWord(target, "DATABASE")) setKind(CatalogObjectKind::Database);
    else if (pg && isWord(target, "SCHEMA")) setKind(CatalogObjectKind::Schema);
    else if (pg && isWord(target, "SEQUENCE")) setKind(CatalogObjectKind::Sequence);
    else if (pg && (isWord(target, "TYPE") || isWord(target, "DOMAIN"))) setKind(CatalogObjectKind::Type);

    for (auto part = *on + 1; part < target; ++part) {
      if (command[part]->kind == TokenKind::Word && command[part]->range.begin == end) {
        expect = Expect::FixedKeywords;
        keywordChoices.push_back(fold(command[part]->value));
        return true;
      }
    }
    const bool routine = executeOnly && !relationPermission;
    const bool relation = kinds.empty() && !routine;
    if (relation && (pg || my) && isWord(target, "TABLE")) {
      if (command[target]->range.begin == end) {
        expect = Expect::FixedKeywords;
        keywordChoices.push_back("TABLE");
        return true;
      }
      ++target;
    }
    if (kinds.empty()) {
      if ((ms || oracle) && (routine || !relationPermission)) {
        kinds.push_back(CatalogObjectKind::Function);
        kinds.push_back(CatalogObjectKind::Procedure);
        if (oracle) kinds.push_back(CatalogObjectKind::Package);
      }
    }

    const auto readName = [&](std::size_t &at, std::size_t maxParts) {
      std::vector<std::string> name;
      while (at < command.size() && ident(*command[at]) && name.size() < maxParts) {
        name.push_back(canonical(*command[at++]));
        if (!isMark(at, ".")) break;
        ++at;
      }
      return name;
    };
    const auto opening = openingParenthesis(before.size());
    const bool listSlot = opening && *opening > 0 && (*opening + 1 == before.size() ||
                           isSymbol(before.back(), ","));
    if (listSlot && qualifier.empty()) {
      const bool beforeOn = before[*opening].range.begin < command[*on]->range.begin;
      const bool functionSignature = !beforeOn && pg &&
          std::any_of(kinds.begin(), kinds.end(), [](auto kind) {
            return kind == CatalogObjectKind::Function || kind == CatalogObjectKind::Procedure;
          });
      if (functionSignature) {
        expect = Expect::Type;
        punctuationCompletion = true;
        return true;
      }
      if (!relation || (!beforeOn && !ms) || parameterPrefix) return false;
      if (beforeOn) {
        auto privilege = *opening - 1;
        if (wordAt(before, privilege, "PRIVILEGES") && privilege) --privilege;
        const bool allowed = wordAt(before, privilege, "UPDATE") || wordAt(before, privilege, "REFERENCES") ||
            ((!ms) && wordAt(before, privilege, "INSERT")) ||
            ((!oracle) && wordAt(before, privilege, "SELECT")) ||
            (ms && options.language.sqlServerAtLeast(16) && wordAt(before, privilege, "UNMASK")) ||
            ((pg || oracle) && wordAt(before, privilege, "ALL"));
        if (!allowed) return false;
      }
      const auto stopAt = principals.value_or(command.size());
      const auto first = readName(target, ms || pg ? 3u : 2u);
      if (first.empty() || (target < stopAt && isMark(target, "."))) return false;
      if (ms && !beforeOn && (target >= stopAt || !isMark(target, "(") ||
          command[target]->range.begin != before[*opening].range.begin)) return false;
      columnListTarget = first;
      excludeEarlierListColumns(*opening);
      punctuationCompletion = true;
      expect = Expect::WriteColumn;
      // PostgreSQL applies a column privilege to every named relation.
      // Use their intersection when the target list is already present.
      if (pg && target < stopAt && isMark(target, ",")) {
        expect = Expect::ColumnList;
        columnListDetail = "column common to the privilege targets";
        if (!catalog) return true;
        const auto firstTable = catalog->findTable(names, first);
        if (!firstTable) return true;
        std::unordered_map<std::string, std::string> common;
        for (const auto &column : firstTable->columns) {
          stop();
          if (common.size() == options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          common.emplace(key(column.name), column.name);
        }
        std::size_t targetCount = 1;
        while (target < stopAt && isMark(target, ",") && !common.empty()) {
          if (targetCount++ == 32) {
            result.truncated = true;
            return true;
          }
          ++target;
          const auto other = readName(target, 3);
          if (other.empty() || target > stopAt) return true;
          const auto table = catalog->findTable(names, other);
          if (!table) return true;
          std::unordered_set<std::string> fields;
          for (const auto &column : table->columns) {
            stop();
            if (common.count(key(column.name))) fields.insert(key(column.name));
          }
          for (auto item = common.begin(); item != common.end();) {
            if (fields.count(item->first)) ++item;
            else item = common.erase(item);
          }
        }
        for (const auto &item : common) listColumns.push_back(item.second);
      }
      return true;
    }

    // A target may be partially typed or immediately follow a comma. Names
    // inside signatures and column lists are handled above.
    if (command[*on]->range.end > end || opening || parameterPrefix) return false;
    if (target >= command.size() || command[target]->range.begin >= end ||
        (before.back().kind == TokenKind::Symbol &&
         (isSymbol(before.back(), ".") || (pg && isSymbol(before.back(), ","))))) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (relation) {
        privilegeRelation = true;
        relations();
      }
      for (const auto kind : kinds)
        objects(kind, ms && routine && kind == CatalogObjectKind::Function
                          ? std::optional<bool>{false} : std::nullopt);
      if (ms && relation && selectPermission) objects(CatalogObjectKind::Function, true);
      if (!quotedPrefix && qualifier.empty() && target == *on + 1) {
        if (pg || my) keywordChoices.push_back("TABLE");
        if ((pg || my) && (routine || !relationPermission)) {
          keywordChoices.push_back("FUNCTION");
          keywordChoices.push_back("PROCEDURE");
          if (pg) keywordChoices.push_back("ROUTINE");
        }
        if (ms) keywordChoices.insert(keywordChoices.end(), {"OBJECT::", "SCHEMA::"});
        if (pg && !relationPermission)
          keywordChoices.insert(keywordChoices.end(), {"SEQUENCE", "TYPE", "SCHEMA", "DATABASE"});
      }
      return true;
    }
    return false;
  }

  bool objectGrammar() {
    if(before.empty())return false;
    auto word=[&](std::size_t i){return i<before.size() && before[i].kind==TokenKind::Word?fold(before[i].value):std::string{};};
    const auto first=word(0),last=word(before.size()-1);
    std::vector<std::string> calls;
    for(std::size_t i=0;i<before.size();++i) {
      if (before[i].value == "(") {
        auto name = i ? word(i - 1) : std::string{};
        if (i >= 2 && isSymbol(before[i - 2], ".") &&
            (name == "CONVERT" || (isDorisGrammar(options.language.extension) &&
                                   (name == "CAST" || name == "TRY_CAST")))) name.clear();
        calls.push_back(std::move(name));
      }
      else if(before[i].value==")" && !calls.empty())calls.pop_back();
    }
    auto typeSlot=before.size();
    if(!qualifier.empty() && before.size()>=2*qualifier.size())typeSlot-=2*qualifier.size();
    const auto prior=typeSlot?word(typeSlot-1):std::string{};
    const bool dorisTry = isDorisGrammar(options.language.extension) && !detail::dorisBefore4(options.language);
    castTypeSlot = !calls.empty() && ((prior == "AS" && (calls.back() == "CAST" ||
        (dorisTry && calls.back() == "TRY_CAST"))) ||
        (options.language.extension == SqlExtension::CockroachDb && calls.back() == "ANNOTATE_TYPE" &&
         typeSlot && isSymbol(before[typeSlot - 1], ",")) ||
        (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
         calls.back() == "CONVERT" && typeSlot && before[typeSlot - 1].value == ","));
    if(castTypeSlot ||
       isSymbol(before.back(), "::") || (typeSlot && isSymbol(before[typeSlot - 1], "::")) ||
       (options.language.extension == SqlExtension::CockroachDb && typeSlot &&
        isSymbol(before[typeSlot - 1], ":::")) ||
       (prior=="TYPE" && first=="ALTER" && word(1)=="TABLE")) {expect=Expect::Type;return true;}
    // RETURN (SELECT a.| ...) is a projection, not a parameter typed as a.…
    if(!qualifier.empty() && typeSlot>=2 && ident(before[typeSlot-1]) &&
        !(cursorQuery && prior=="SELECT") &&
        (before[typeSlot-2].value=="(" || before[typeSlot-2].value=="," || word(typeSlot-2)=="COLUMN" || word(typeSlot-2)=="DECLARE") &&
        (first=="CREATE" || first=="DECLARE" || first=="ALTER")) {expect=Expect::Type;return true;}

    if(first=="USE"){objectKind=CatalogObjectKind::Database;expect=Expect::CatalogObject;return true;}
    if(first=="SET" && before.size()>=3 && word(1)=="SEARCH_PATH" &&
       (word(2)=="TO" || before[2].value=="=")) {objectKind=CatalogObjectKind::Schema;expect=Expect::CatalogObject;return true;}
    const bool create=first=="CREATE",target=create || first=="DROP" || first=="ALTER" ||
      first=="COMMENT" || first=="TRUNCATE" || first=="RENAME" || first=="REFRESH";
    if(!target)return false;
    std::size_t at=1;
    for(;at<before.size();++at) {
      auto w=word(at);
      if (create && at == 1 && options.language.extension == SqlExtension::CockroachDb &&
          (w == "INVERTED" || w == "VECTOR")) continue;
      if(w=="OR" || w=="REPLACE" || w=="TEMP" || w=="TEMPORARY" || w=="UNIQUE" ||
          w=="CONCURRENTLY" || w=="MATERIALIZED" || w=="ON" || w=="PUBLIC" || w=="GLOBAL" || w=="UNLOGGED")continue;
      break;
    }
    if (create && before.size() == 1 && options.language.extension == SqlExtension::CockroachDb &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      add("INVERTED INDEX", "INVERTED INDEX ", "CockroachDB inverted index", CompletionKind::Keyword, 135);
      add("VECTOR INDEX", "VECTOR INDEX ", "CockroachDB vector index", CompletionKind::Keyword, 135);
    }
    if (at >= before.size()) {
      if ((create || first == "DROP" || first == "ALTER") && qualifier.empty() && !quotedPrefix &&
          hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresUserTypes))
        add("TYPE", "TYPE ", "user-defined type", CompletionKind::Keyword, 135);
      return false;
    }
    const auto object=word(at);
    static const std::map<std::string,CatalogObjectKind> kinds={
      {"TABLE",CatalogObjectKind::Table},{"VIEW",CatalogObjectKind::View},{"INDEX",CatalogObjectKind::Index},
      {"SEQUENCE",CatalogObjectKind::Sequence},{"SCHEMA",CatalogObjectKind::Schema},{"DATABASE",CatalogObjectKind::Database},
      {"TRIGGER",CatalogObjectKind::Trigger},{"FUNCTION",CatalogObjectKind::Function},{"PROCEDURE",CatalogObjectKind::Procedure},
      {"PROC",CatalogObjectKind::Procedure},{"TYPE",CatalogObjectKind::Type},{"SYNONYM",CatalogObjectKind::Synonym},
      {"PACKAGE",CatalogObjectKind::Package},{"EVENT",CatalogObjectKind::Event}};
    auto found=kinds.find(object);if(found==kinds.end())return false;
    objectKind=found->second;
    if (first == "DROP" && objectKind == CatalogObjectKind::Index && before.size() == at + 1 &&
        dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
        options.language.postgresAtLeast(9) && qualifier.empty() && !quotedPrefix && !parameterPrefix)
      add("CONCURRENTLY", "CONCURRENTLY ", "concurrent PostgreSQL index removal", CompletionKind::Keyword, 135);
    if (object == "VIEW" && at && word(at - 1) == "MATERIALIZED") {
      // MySQL-family DROP targets are supplied by the dialect parser.
      // Do not guess another name after an already complete target.
      if (first == "DROP" && mysql(dialect)) {
        expect = Expect::FixedKeywords;
        return true;
      }
      objectKind = CatalogObjectKind::MaterializedView;
    }
    // CREATE names are declarations, not expression or existing-object uses.
    // Only the name slot is handled here; column/body grammar remains separate.
    for(std::size_t i=at+1;i<before.size();++i) {
      auto w=word(i);
      if(w=="ON" && create && (object=="INDEX" || object=="TRIGGER")) {
        bool inRelationSlot = (i == before.size() - 1);
        if (!inRelationSlot && before.back().value == ".") {
          inRelationSlot = true;
          for (std::size_t j = i + 1, step = 0; j < before.size(); ++j, ++step) {
            const bool expectDot = (step % 2) == 1;
            if (expectDot ? (before[j].value != ".") : !ident(before[j])) {
              inRelationSlot = false;
              break;
            }
          }
        }
        if (inRelationSlot) { expect = Expect::Relation; return true; }
        return false;
      }
      if(before[i].value=="(" || before[i].value==")" || before[i].value==";" ||
         w=="AS" || w=="IS" || w=="TO" || w=="RENAME" || w=="ADD" || w=="SET" || w=="RESET" || w=="OWNER" ||
         w=="ALTER" || w=="COLUMN" || w=="MODIFY" || w=="CHANGE" || w=="DROP" || w=="ENABLE" || w=="DISABLE" || w=="RESTART" || w=="INCREMENT")return false;
      if(before[i].value!="," && before[i].value!="." && !ident(before[i]))return false;
    }
    expect=create?Expect::ObjectDeclaration:Expect::CatalogObject;return true;
  }
  bool rowFunctionEndsAt(std::size_t end) {
    if (dialect!=Dialect::PostgreSQL || end<4 || before[end-1].kind!=TokenKind::Symbol ||
        before[end-1].value!=")") return false;
    const auto word=[&](std::size_t at,std::string_view spelling) {
      return before[at].kind==TokenKind::Word && fold(before[at].value)==spelling;
    };
    std::size_t closed=0;
    for (auto i=end; i>1 && end-i<384;) {
      stop();
      const auto &token=before[--i];
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value==")") ++closed;
      else if (token.value=="(" && --closed==0) {
        auto name=i-1;
        if (name && word(name,"FROM") && word(name-1,"ROWS")) {
          --name;
        } else {
          if (!ident(before[name])) return false;
          while (name >= 2 && isSymbol(before[name - 1], ".") && ident(before[name - 2]))
            name -= 2;
        }
        if (name && word(name-1,"LATERAL")) --name;
        if (!name) return false;
        if (word(name-1,"FROM") || word(name-1,"JOIN") || word(name-1,"USING")) return true;
        if (before[name-1].kind!=TokenKind::Symbol || before[name-1].value!=",") return false;
        // Commas in SELECT lists do not introduce table sources.
        std::size_t depth=0;
        for (auto at=name-1;at>0 && name-at<384;) {
          const auto &token=before[--at];
          if (token.kind==TokenKind::Symbol && token.value==")") ++depth;
          if (token.kind==TokenKind::Symbol && token.value=="(") {
            if (!depth) return false;
            --depth;
          }
          if (depth || token.kind!=TokenKind::Word) continue;
          if (word(at,"FROM")) return true;
          if (word(at,"SELECT") || word(at,"WHERE") || word(at,"BY") || word(at,"HAVING")) return false;
        }
        return false;
      }
    }
    return false;
  }
  bool rowOrdinalityGrammar() {
    if (before.size()<5 || quotedPrefix || parameterPrefix || !qualifier.empty() ||
        before.back().kind!=TokenKind::Word || fold(before.back().value)!="WITH" ||
        !rowFunctionEndsAt(before.size()-1)) return false;
    const auto after=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t at) { return token.range.begin<at; });
    const auto next=std::find_if(after,tokens.end(),
        [](const Token &token) { return token.kind!=TokenKind::Comment; });
    if (next!=tokens.end() && next->kind==TokenKind::Word && fold(next->value)=="ORDINALITY")
      return false;
    keywordChoices={"ORDINALITY"};
    expect=Expect::FixedKeywords;
    return true;
  }
  bool groupConcatGrammar() {
    if (!mysql(dialect) || options.language.extension != SqlExtension::None ||
        parameterPrefix || quotedPrefix || !qualifier.empty() || before.size() < 2) return false;
    std::size_t depth = 0, open = before.size();
    for (auto i = before.size(); i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], ")")) ++depth;
      else if (isSymbol(before[i], "(")) {
        if (depth) --depth;
        else { open = i; break; }
      }
    }
    if (!open || open == before.size() || (open >= 2 && isSymbol(before[open - 2], "."))) return false;
    const bool jsonArray = dialect == Dialect::MariaDB && mySqlJsonAggregateAvailable(dialect, options.language) &&
                           wordAt(before, open - 1, "JSON_ARRAYAGG");
    if (!jsonArray && !wordAt(before, open - 1, "GROUP_CONCAT")) return false;
    const auto last = [&](std::string_view word) { return wordAt(before, before.size() - 1, word); };
    if (open + 1 == before.size()) {
      add("DISTINCT", "DISTINCT ", "aggregate distinct values", CompletionKind::Keyword, 154);
      if (dialect == Dialect::TiDB)
        add("ALL", "ALL ", "all aggregate values", CompletionKind::Keyword, 153);
      return false;
    }
    enum class Clause { Value, Order, Separator, Limit };
    auto clause = Clause::Value;
    for (auto i = open + 1; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) ++depth;
      else if (isSymbol(before[i], ")")) --depth;
      else if (!depth && !(i && isSymbol(before[i - 1], "."))) {
        if (wordAt(before, i, "ORDER")) clause = Clause::Order;
        else if (!jsonArray && wordAt(before, i, "SEPARATOR")) clause = Clause::Separator;
        else if (wordAt(before, i, "LIMIT")) clause = Clause::Limit;
      }
    }
    if (clause == Clause::Order && last("ORDER")) {
      expect = Expect::FixedKeywords;
      keywordChoices = {"BY"};
      return true;
    }
    if (clause == Clause::Separator && last("SEPARATOR")) {
      expect = Expect::FixedKeywords;
      add("', '", "', '", "delimiter between values", CompletionKind::Snippet, 155);
      return true;
    }
    if (clause == Clause::Limit) {
      expect = Expect::FixedKeywords;
      if (last("LIMIT") || last("OFFSET") || isSymbol(before.back(), ",")) {
        punctuationCompletion = true;
        add("10", "10", "number of rows", CompletionKind::Snippet, 150);
        add("?", "?", "bind the row count", CompletionKind::Snippet, 145);
      } else if (before.size() >= 2 && wordAt(before, before.size() - 2, "LIMIT")) {
        keywordChoices = {"OFFSET"};
      }
      return true;
    }
    const auto &end = before.back();
    const bool endedValue = end.kind == TokenKind::Identifier || end.kind == TokenKind::Number ||
        end.kind == TokenKind::String || end.kind == TokenKind::BinaryLiteral ||
        isSymbol(end, ")") || (end.kind == TokenKind::Word && !last("DISTINCT") &&
        !last("DISTINCTROW") && !last("ALL") && !last("BY") && !last("AND") &&
        !last("OR") && !last("NOT") && !last("WHEN") && !last("THEN") && !last("ELSE"));
    if (!endedValue) return false;
    if (clause == Clause::Value)
      add("ORDER BY", "ORDER BY ", "order values inside the aggregate", CompletionKind::Keyword, 153);
    else if (clause == Clause::Order && !last("ASC") && !last("DESC")) {
      add("ASC", "ASC", "ascending aggregate order", CompletionKind::Keyword, 145);
      add("DESC", "DESC", "descending aggregate order", CompletionKind::Keyword, 145);
    }
    if (!jsonArray && clause != Clause::Separator)
      add("SEPARATOR", "SEPARATOR ''", "delimiter between values", CompletionKind::Keyword, 154, 11);
    if (dialect == Dialect::MariaDB)
      add("LIMIT", "LIMIT ", "limit inputs to this aggregate", CompletionKind::Keyword, 152);
    expect = Expect::FixedKeywords;
    return true;
  }
  bool oracleListAggGrammar() {
    if (dialect != Dialect::Oracle || quotedPrefix || parameterPrefix || !qualifier.empty() || before.size() < 3)
      return false;
    const auto size = before.size();
    const auto word = [&](std::size_t i, std::string_view name) { return i < size && wordAt(before, i, name); };
    const auto symbol = [&](std::size_t i, std::string_view punct) { return i < size && isSymbol(before[i], punct); };
    const auto offer = [&](std::vector<std::string> choices) {
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto listOpen = [&](std::size_t open) {
      return open && word(open - 1, "LISTAGG") && (open == 1 || !symbol(open - 2, "."));
    };
    const auto completedOpen = [&](std::size_t end) -> std::optional<std::size_t> {
      if (!symbol(end, ")")) return {};
      std::size_t depth = 1;
      for (auto i = end; i > 0;) {
        --i;
        if ((i & 63u) == 0) stop();
        if (symbol(i, ")")) ++depth;
        else if (symbol(i, "(") && --depth == 0) return i;
      }
      return {};
    };
    const auto finishedList = [&](std::size_t end) {
      const auto open = completedOpen(end);
      return open && listOpen(*open);
    };
    const auto last = size - 1;
    if (word(last, "WITHIN") && finishedList(last - 1)) return offer({"GROUP"});
    if (last >= 2 && word(last, "GROUP") && word(last - 1, "WITHIN") && finishedList(last - 2))
      return offer({"("});
    if (last >= 3 && symbol(last, "(") && word(last - 1, "GROUP") && word(last - 2, "WITHIN") && finishedList(last - 3)) {
      punctuationCompletion = true;
      return offer({"ORDER BY"});
    }
    if (last >= 4 && word(last, "ORDER") && symbol(last - 1, "(") && word(last - 2, "GROUP") &&
        word(last - 3, "WITHIN") && finishedList(last - 4)) return offer({"BY"});
    const auto finishedOrder = [&](std::size_t close) {
      const auto open = completedOpen(close);
      return open && *open >= 3 && word(*open - 1, "GROUP") && word(*open - 2, "WITHIN") && finishedList(*open - 3);
    };
    if (finishedList(last) || finishedOrder(last)) {
      const auto next = nextCompletionToken();
      const auto following = next != tokens.end() && next->kind == TokenKind::Word ? fold(next->value) : std::string{};
      if (finishedList(last) && following != "WITHIN" && following != "OVER") {
        const std::string order = "WITHIN GROUP (ORDER BY ";
        add("WITHIN GROUP", order + ")", "order values inside Oracle LISTAGG", CompletionKind::Keyword, 155, order.size());
      }
      if (following != "OVER" && following != "WITHIN")
        add("OVER", "OVER ()", "analyze LISTAGG in partitions", CompletionKind::Keyword, 150, 6);
      return false;
    }
    if (symbol(last, "(") && word(last - 1, "OVER") && (finishedList(last - 2) || finishedOrder(last - 2))) {
      punctuationCompletion = true;
      return offer({"PARTITION BY"});
    }
    std::size_t depth = 0;
    for (auto i = size; i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      if (symbol(i, ")")) { ++depth; continue; }
      if (!symbol(i, "(")) continue;
      if (depth) { --depth; continue; }
      if (!listOpen(i)) return false;
      auto on = size;
      for (auto j = i + 1; j < size; ++j) {
        if ((j & 63u) == 0) stop();
        if (symbol(j, "(")) ++depth;
        else if (symbol(j, ")") && depth) --depth;
        else if (!depth && word(j, "ON")) { on = j; break; }
      }
      if (on == size) {
        if (last == i || symbol(last, ",")) punctuationCompletion = true;
        const auto kind = before[last].kind;
        if (last > i && !word(last, "DISTINCT") && !word(last, "ALL") &&
            (ident(before[last]) || kind == TokenKind::String || kind == TokenKind::Number ||
             kind == TokenKind::Parameter || symbol(last, ")")))
          add("ON OVERFLOW", "ON OVERFLOW ", "Oracle LISTAGG size limit policy", CompletionKind::Keyword, 155);
        return false;
      }
      if (last == on) return offer({"OVERFLOW"});
      if (!word(on + 1, "OVERFLOW")) return false;
      if (last == on + 1) return offer({"TRUNCATE", "ERROR"});
      if (word(on + 2, "ERROR")) return offer({});
      if (!word(on + 2, "TRUNCATE")) return false;
      if (word(last, "WITH") || word(last, "WITHOUT")) return offer({"COUNT"});
      if (word(last, "COUNT") && (word(last - 1, "WITH") || word(last - 1, "WITHOUT"))) return offer({});
      add("WITH COUNT", "WITH COUNT", "include the number of omitted values", CompletionKind::Keyword, 155);
      add("WITHOUT COUNT", "WITHOUT COUNT", "omit the number of truncated values", CompletionKind::Keyword, 155);
      return false;
    }
    return false;
  }
  bool sqlServerExactOrderedSetAt(std::size_t close) {
    if (dialect != Dialect::SQLServer || close >= before.size() || !isSymbol(before[close], ")"))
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
  bool orderedSetGrammar() {
    const bool exact = featureStatus(dialect, options.language, SqlFeature::SqlServerExactPercentiles) == FeatureStatus::Available;
    const bool approximate = featureStatus(dialect, options.language, SqlFeature::SqlServerApproxPercentiles) == FeatureStatus::Available;
    const bool concat = featureStatus(dialect, options.language, SqlFeature::SqlServerStringAggOrder) == FeatureStatus::Available;
    const bool postgres = dialect == Dialect::PostgreSQL;
    if ((!exact && !approximate && !concat && !postgres) || quotedPrefix || parameterPrefix ||
        !qualifier.empty() || before.size()<3) return false;
    const auto i=before.size()-1;
    const auto sqlServerPercentile = [&](std::size_t name) {
      if (before[name].kind != TokenKind::Word || (name && isSymbol(before[name - 1], "."))) return false;
      const auto native = fold(before[name].value);
      return (exact && sqlServerExactPercentile(native)) || (approximate && sqlServerApproxPercentile(native));
    };
    const auto existing = [&](std::string_view keyword) {
      const auto end = skipHorizontal(result.replacement.end);
      const auto next = std::find_if(tokens.begin(), tokens.end(), [&](const auto &token) {
        return token.kind != TokenKind::Comment && token.range.begin >= end;
      });
      return next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == keyword;
    };
    if (exact && sqlServerExactOrderedSetAt(i) && !existing("OVER")) {
      add("OVER", "OVER ()", "SQL Server percentile window", CompletionKind::Keyword, 155, 6);
      expect = Expect::FixedKeywords;
      return true;
    }
    if (exact && wordAt(before, i, "OVER") && sqlServerExactOrderedSetAt(i - 1)) {
      add("PARTITION BY", "(PARTITION BY )", "SQL Server percentile partition", CompletionKind::Keyword, 155, 14);
      expect = Expect::FixedKeywords;
      return true;
    }
    if (isSymbol(before[i], "(") && sqlServerPercentile(i - 1)) {
      expect = Expect::FixedKeywords;
      for (const auto *value : {"0.1", "0.5", "0.9"})
        add(value, value, "percentile fraction", CompletionKind::Snippet, 150);
      return true;
    }
    if (wordAt(before,i,"WITHIN") && isSymbol(before[i-1],")"))
      keywordChoices=postgres && options.language.calciteExtensions?std::vector<std::string>{"GROUP","DISTINCT"}:
          std::vector<std::string>{"GROUP"};
    else if (i>=2 && isSymbol(before[i],"(") && wordAt(before,i-1,"GROUP") && wordAt(before,i-2,"WITHIN"))
      keywordChoices={"ORDER BY"};
    else if (i>=3 && wordAt(before,i,"ORDER") && isSymbol(before[i-1],"(") &&
             wordAt(before,i-2,"GROUP") && wordAt(before,i-3,"WITHIN"))
      keywordChoices={"BY"};
    else if (isSymbol(before[i],")")) {
      std::size_t depth=1, open=i;
      while (open) {
        if ((open&63u)==0) stop();
        --open;
        if (isSymbol(before[open],")")) ++depth;
        if (isSymbol(before[open],"(") && --depth==0) break;
      }
      if (!open || depth) return false;
      const bool supported = postgres ?
          wordAt(before,open-1,"MODE") || wordAt(before,open-1,"PERCENTILE_DISC") ||
          wordAt(before,open-1,"PERCENTILE_CONT") :
          sqlServerPercentile(open - 1) || (concat && wordAt(before, open - 1, "STRING_AGG") &&
              (open < 2 || !isSymbol(before[open - 2], ".")));
      if (!supported || existing("WITHIN")) return false;
      const std::string clause="WITHIN GROUP (ORDER BY ";
      const bool analytic = exact && sqlServerExactPercentile(fold(before[open - 1].value));
      add("WITHIN GROUP",clause + (analytic ? ") OVER ()" : ")"),
          postgres ? "ordered-set aggregate" : "SQL Server aggregate ordering",
          CompletionKind::Keyword,150,clause.size());
    } else return false;
    expect=Expect::FixedKeywords;
    return true;
  }
  bool unpivotHeaderGrammar() {
    const bool nullOptions=unpivotNullOptions();
    if ((!nullOptions && dialect!=Dialect::SQLServer) || quotedPrefix || parameterPrefix ||
        !qualifier.empty() || before.size()<4) return false;
    const auto end=before.size();
    const auto keyword=[&](std::vector<std::string> choices) {
      keywordChoices=std::move(choices);
      expect=Expect::FixedKeywords;
      return true;
    };
    const auto nullMode=[&](std::size_t i) {
      return wordAt(before,i,"INCLUDE") || wordAt(before,i,"EXCLUDE");
    };
    if (nullOptions && wordAt(before,end-1,"UNPIVOT"))
      return keyword({"INCLUDE NULLS","EXCLUDE NULLS"});
    if (nullOptions && wordAt(before,end-2,"UNPIVOT") && nullMode(end-1))
      return keyword({"NULLS"});
    if (unpivotHasFor(end)) return keyword({"FOR"});
    if (unpivotHasIn(end)) return keyword({"IN"});
    return false;
  }
  bool unpivotInputGrammar() {
    if (!unpivotInputClosings) return false;
    expect=Expect::ColumnList;
    columnListDetail="input column of UNPIVOT";
    const auto markerName=canonicalIdentifier(dialect,marker,false);
    for (const auto *program:programs)
      for (const auto &query:program->queries)
        for (const auto &table:query.tables) {
          stop();
          if (!table.unpivot || !table.unpivotInput) continue;
          const auto &inputs=table.unpivot->inputs;
          const auto branch=std::find_if(inputs.begin(),inputs.end(),[&](const auto &input) {
            return std::find(input.columns.begin(),input.columns.end(),markerName)!=input.columns.end();
          });
          if (branch==inputs.end()) continue;
          const auto exclude=[&](const auto &input) {
            for (const auto &field:input.columns)
              if (field!=markerName) assignedColumns.insert(key(field));
          };
          if (table.unpivot->measures.size()==1)
            for (const auto &input:inputs) exclude(input);
          else exclude(*branch);
          for (const auto &field:table.unpivotInput->columns) listColumns.push_back(field.name);
          return true;
        }
    return true;
  }
  bool pivotGrammar() {
    if (pivotSite==PivotSite::None) return false;
    expect=Expect::FixedKeywords;
    if (pivotSite==PivotSite::For || pivotSite==PivotSite::In) {
      if (!quotedPrefix) keywordChoices={pivotSite==PivotSite::For?"FOR":"IN"};
    } else if (pivotSite==PivotSite::Aggregate) {
      const bool literalBuckets=unpivotNullOptions();
      if (!quotedPrefix)
        for (const std::string name:{"SUM","COUNT","AVG","MIN","MAX","COUNT_BIG"}) {
          if (literalBuckets && name=="COUNT_BIG") continue;
          const bool star=literalBuckets && name=="COUNT";
          const auto insert=name+(star?"(*)":"()");
          add(name,insert,"aggregate in PIVOT",CompletionKind::Function,145,name.size()+1,star?1:0);
        }
    } else {
      expect=Expect::ColumnList;
      columnListDetail=pivotSite==PivotSite::Argument?"aggregate input of PIVOT":"axis input of PIVOT";
      const auto markerName=canonicalIdentifier(dialect,marker,false);
      for (const auto *program:programs)
        for (const auto &query:program->queries)
          for (const auto &table:query.tables) {
            stop();
            if (!table.pivot || !table.pivotInput) continue;
            const auto &slot=pivotSite==PivotSite::Argument?table.pivot->argument:table.pivot->axes;
            if (std::find(slot.begin(),slot.end(),markerName)==slot.end()) continue;
            if (pivotSite==PivotSite::Axis)
              for (const auto &column:slot)
                if (column!=markerName) assignedColumns.insert(key(column));
            for (const auto &field:table.pivotInput->columns) listColumns.push_back(field.name);
            result.parsedScope=true;
            return true;
          }
    }
    return true;
  }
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
  void locateWildcardExclusion() {
    const auto extension = options.language.extension;
    const bool starRocks = extension == SqlExtension::StarRocks;
    const bool doris = isDorisGrammar(extension);
    if (parameterPrefix || (!doris && !qualifier.empty()) || before.size() < 2) return;
    const auto modifierAt = [&](std::size_t index) {
      return (starRocks && wordAt(before, index, "EXCLUDE")) ||
             ((extension == SqlExtension::ClickHouse || starRocks || doris) && wordAt(before, index, "EXCEPT"));
    };
    if (!starRocks && !doris && extension != SqlExtension::ClickHouse) return;
    const auto open = openingParenthesis(before.size());
    if (open && *open >= 2 && modifierAt(*open - 1) &&
        (*open + 1 == before.size() || isSymbol(before.back(), ",") ||
         (doris && !qualifier.empty() && isSymbol(before.back(), ".")))) {
      wildcardExclusionStar = wildcardModifierStar(*open - 1, doris ? "REPLACE" : "");
      if (wildcardExclusionStar) wildcardExclusionOpening = open;
    } else if (!starRocks && !doris && modifierAt(before.size() - 1) &&
               isSymbol(before[before.size() - 2], "*")) {
      wildcardExclusionStar = before.size() - 2;
    }
  }
  void dorisWildcardColumns(const std::vector<std::string> &starRelation) {
    const auto matches = [](const ModelTable &table, const auto &reverseName) {
      if (reverseName.empty()) return true;
      if (!table.alias.empty()) return reverseName.size() == 1 && table.alias == reverseName.front();
      return reverseName.size() <= table.name.size() &&
          std::equal(reverseName.begin(), reverseName.end(), table.name.rbegin());
    };
    std::unordered_map<std::string, std::vector<std::vector<std::string>>> used;
    const auto replacements = dorisReplacementOpening.has_value();
    const auto addExclusions = [&](std::size_t start, std::size_t end) {
      std::vector<std::string> name;
      const auto add = [&] {
        if (name.empty()) return;
        const auto column = fold(name.back());
        name.pop_back();
        std::reverse(name.begin(), name.end());
        used[column].push_back(std::move(name));
        name.clear();
      };
      for (auto i = start; i < end; ++i) {
        stop();
        if (isSymbol(before[i], ",")) add();
        else if (ident(before[i])) name.push_back(before[i].value);
      }
      if (end < before.size()) add();
    };
    if (replacements) {
      if (cursorQuery)
        for (const auto &projection : cursorQuery->projections) {
          const auto &expression = cursorQuery->expressions.at(projection.expression);
          if (expression.kind != ExprKind::Star ||
              expression.origin.end + base != before[*dorisReplacementStar].range.end) continue;
          for (const auto &column : projection.excludedColumns) {
            std::vector<std::string> prefix(column.name.rbegin() + 1, column.name.rend());
            used[fold(column.name.back())].push_back(std::move(prefix));
          }
        }
      const auto lead = *dorisReplacementOpening - 1;
      if (lead && isSymbol(before[lead - 1], ")"))
        if (const auto exclusions = openingParenthesis(lead - 1); exclusions)
          addExclusions(*exclusions + 1, lead - 1);
      std::size_t depth = 0;
      for (auto i = *dorisReplacementOpening + 1; i < before.size(); ++i) {
        stop();
        if (isSymbol(before[i], "(")) ++depth;
        else if (isSymbol(before[i], ")") && depth) --depth;
        else if (!depth && isSymbol(before[i], ",") && i && ident(before[i - 1]))
          used[fold(before[i - 1].value)].push_back({});
      }
    } else {
      addExclusions(*wildcardExclusionOpening + 1, before.size());
      if (cursorQuery)
        for (const auto &projection : cursorQuery->projections) {
          const auto &expression = cursorQuery->expressions.at(projection.expression);
          if (expression.kind != ExprKind::Star ||
              expression.origin.end + base != before[*wildcardExclusionStar].range.end) continue;
          for (const auto &replacement : projection.replacements)
            used[fold(replacement.target)].push_back({});
        }
    }
    struct Candidate {
      const ModelTable *table;
      const ColumnDefinition *column;
    };
    std::vector<Candidate> candidates;
    std::unordered_map<std::string, std::size_t> counts;
    const std::vector<std::string> selected(qualifier.rbegin(), qualifier.rend());
    const auto collect = [&](const ModelTable &table) {
      if (!table.definition || !matches(table, selected)) return;
      for (const auto &column : table.definition->columns) {
        stop();
        if (candidates.size() >= options.maxCatalogEntries) {
          result.truncated = true;
          break;
        }
        ++counts[fold(column.name)];
        candidates.push_back({&table, &column});
      }
    };
    if (cursorQuery)
      for (const auto &table : cursorQuery->tables) collect(table);
    else
      for (const auto &relation : visible) collect(relation.table);
    for (const auto &candidate : candidates) {
      stop();
      const auto &table = *candidate.table;
      const auto &column = candidate.column->name;
      if (selected.empty() && !matches(table, starRelation)) continue;
      const auto keyName = fold(column);
      const auto excluded = used.find(keyName);
      if (excluded != used.end() &&
          std::any_of(excluded->second.begin(), excluded->second.end(), [&](const auto &prefix) {
            stop();
            return matches(table, prefix);
          })) continue;
      if (!selected.empty() || counts.at(keyName) == 1) {
        listColumns.push_back(column);
      } else if (!replacements && (!table.alias.empty() || !table.name.empty())) {
        const auto &relation = table.alias.empty() ? table.name.back() : table.alias;
        add(relation + "." + column, spelling(relation) + "." + spelling(column),
            "qualify the column to exclude", CompletionKind::Column, 140, std::string::npos, 0,
            result.replacement, column);
      }
    }
  }
  void locateDuckDbWildcard() {
    if (options.language.extension != SqlExtension::DuckDb || parameterPrefix || before.size() < 3) return;
    const auto isModifier = [&](std::size_t index) {
      return wordAt(before, index, "EXCLUDE") || wordAt(before, index, "REPLACE") ||
             wordAt(before, index, "RENAME");
    };
    const auto backward = [&](std::size_t end, auto accepts) -> std::optional<std::size_t> {
      std::size_t depth = 0;
      while (end) {
        --end;
        if ((end & 127u) == 0) stop();
        if (isSymbol(before[end], ")")) ++depth;
        else if (isSymbol(before[end], "(")) {
          if (!depth) break;
          --depth;
        } else if (!depth) {
          if (accepts(end)) return end;
          if (wordAt(before, end, "SELECT") || wordAt(before, end, "FROM") ||
              isSymbol(before[end], ",") || isSymbol(before[end], ";")) break;
        }
      }
      return {};
    };
    auto opening = openingParenthesis(before.size());
    if (opening && (!*opening || !isModifier(*opening - 1))) opening.reset();
    const auto modifier = opening ? std::optional<std::size_t>(*opening - 1) : backward(before.size(), isModifier);
    if (!modifier) return;
    const auto star = backward(*modifier, [&](std::size_t i) {
      return i && isSymbol(before[i], "*") && (isSymbol(before[i - 1], ".") ||
          isSymbol(before[i - 1], ",") || wordAt(before, i - 1, "SELECT") ||
          wordAt(before, i - 1, "ALL") || wordAt(before, i - 1, "DISTINCT"));
    });
    if (!star) return;

    bool alias = false;
    std::size_t depth = 0;
    for (auto i = opening ? *opening + 1 : *modifier + 1; i < before.size(); ++i) {
      if ((i & 127u) == 0) stop();
      if (isSymbol(before[i], "(")) ++depth;
      else if (isSymbol(before[i], ")") && depth) --depth;
      else if (!depth && wordAt(before, i, "AS")) alias = true;
      else if (!depth && isSymbol(before[i], ",")) alias = false;
    }
    using Kind = DuckDbWildcardKind;
    const auto kind = wordAt(before, *modifier, "EXCLUDE") ? Kind::Exclude :
        wordAt(before, *modifier, "RENAME") ? (alias ? Kind::RenameTarget : Kind::RenameSource) :
        alias ? Kind::ReplaceTarget : Kind::ReplaceValue;
    duckDbWildcard = DuckDbWildcardSite{*star, opening.has_value(), kind};
  }
  std::string duckDbWildcardRecovery() const {
    if (!duckDbWildcard) return {};
    const auto next = nextCompletionToken();
    const bool boundary = next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") ||
        (next->kind == TokenKind::Word && (fold(next->value) == "FROM" ||
                                          fold(next->value) == "REPLACE" || fold(next->value) == "RENAME"));
    const bool close = next != tokens.end() && isSymbol(*next, ")");
    using Kind = DuckDbWildcardKind;
    std::string suffix;
    if ((boundary || close) && (duckDbWildcard->kind == Kind::RenameSource ||
                                duckDbWildcard->kind == Kind::ReplaceValue))
      suffix = " AS nvd_wildcard_target";
    if (boundary && duckDbWildcard->open) suffix += ")";
    return suffix;
  }
  bool duckDbColumnSelectorGrammar() {
    using Site = DuckDbColumnCompletion;
    const auto site = nameSite.duckDbColumns;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix) return true;
    if (site == Site::Argument) {
      if (!quotedPrefix)
        add("*", "*", "all visible columns", CompletionKind::Keyword, 147);
      if (qualifier.empty() && !quotedPrefix) {
        add("LAMBDA", "lambda column_name: ", "select by column name or optional index",
            CompletionKind::Snippet, 143, 7, 11);
        add("['']", "['']", "choose columns by name", CompletionKind::Keyword, 144, 2);
        add("''", "''", "choose columns by regular expression", CompletionKind::Keyword, 140, 1);
        for (const auto &relation : visible) {
          stop();
          if (relation.alias.empty()) continue;
          add(relation.alias + ".*", spelling(relation.alias) + ".*",
              "columns from " + relation.alias, CompletionKind::Alias, 136);
        }
      }
      return true;
    }
    if (!qualifier.empty() || quotedPrefix) return true;
    std::set<std::string> listed;
    for (const auto &name : nameSite.duckDbSelectedColumns) listed.insert(fold(name));
    std::size_t visited = 0;
    for (const auto &relation : visible) {
      const auto table = definition(relation);
      if (!table) continue;
      for (const auto &column : table->columns) {
        if ((visited++ & 127u) == 0) stop();
        if (visited > options.maxCatalogEntries) { result.truncated = true; return true; }
        if (!listed.insert(fold(column.name)).second) continue;
        std::string literal = "'";
        for (const auto ch : column.name) {
          if (ch == '\'') literal += '\'';
          literal += ch;
        }
        literal += '\'';
        add(column.name, literal, "column selected by its name", CompletionKind::Column, 145);
      }
    }
    return true;
  }
  bool duckDbWildcardGrammar() {
    using Kind = DuckDbWildcardKind;
    if (!duckDbWildcard || duckDbWildcard->kind == Kind::ReplaceValue) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const bool replace = duckDbWildcard->kind == Kind::ReplaceTarget;
    if (duckDbWildcard->kind == Kind::RenameTarget || (replace && !qualifier.empty())) return true;
    const auto overlaps = [&](const auto &a, const auto &b) {
      const auto size = std::min(a.size(), b.size());
      return std::equal(a.rbegin(), a.rbegin() + size, b.rbegin(),
          [&](const auto &x, const auto &y) { return fold(x) == fold(y); });
    };
    std::vector<std::string> prefix;
    for (auto i = duckDbWildcard->star; i >= 2 && isSymbol(before[i - 1], ".") && ident(before[i - 2]); i -= 2)
      prefix.insert(prefix.begin(), before[i - 2].value);

    std::unordered_map<std::string, std::vector<std::vector<std::string>>> used;
    const auto record = [&](const std::vector<std::string> &name) {
      used[fold(name.back())].push_back(name);
    };
    if (cursorQuery)
      for (const auto &projection : cursorQuery->projections) {
        stop();
        const auto &star = cursorQuery->expressions.at(projection.expression);
        if (star.kind != ExprKind::Star || star.origin.end + base != before[duckDbWildcard->star].range.end)
          continue;
        for (const auto &column : projection.excludedColumns) record(column.name);
        for (const auto &column : projection.replacements) record({column.target});
        for (const auto &column : projection.renames) record(column.source);
        break;
      }

    std::unordered_set<std::string> offered;
    std::size_t examined = 0;
    const auto collect = [&](const ModelTable &table) {
      if (!table.definition) return;
      auto owner = table.alias.empty() ? table.name : std::vector<std::string>{table.alias};
      if (owner.empty()) owner = {table.definition->name};
      if ((!prefix.empty() && (owner.size() < prefix.size() || !overlaps(owner, prefix))) ||
          (!qualifier.empty() && (owner.size() < qualifier.size() || !overlaps(owner, qualifier)))) return;
      for (const auto &column : table.definition->columns) {
        stop();
        if (examined++ >= options.maxCatalogEntries) { result.truncated = true; break; }
        auto folded = fold(column.name);
        if (offered.count(folded)) continue;
        auto name = qualifier;
        name.push_back(column.name);
        if (const auto found = used.find(folded); found != used.end() &&
            std::any_of(found->second.begin(), found->second.end(), [&](const auto &entry) {
              return overlaps(entry, name);
            })) continue;
        offered.insert(std::move(folded));
        add(column.name, spelling(column.name, quotedPrefix),
            replace ? "column to replace" : duckDbWildcard->kind == Kind::RenameSource
                ? "source column to rename" : "column to exclude",
            CompletionKind::Column, 145);
      }
    };
    if (cursorQuery)
      for (const auto &table : cursorQuery->tables) collect(table);
    else
      for (const auto &relation : visible) collect(relation.table);
    return true;
  }
  bool wildcardExclusionGrammar() {
    if (!wildcardExclusionStar && !dorisReplacementStar) return false;
    const auto star = dorisReplacementStar ? *dorisReplacementStar : *wildcardExclusionStar;
    std::vector<std::string> selected;
    const bool foldColumns = options.language.extension == SqlExtension::StarRocks;
    const auto relationName = [](const auto &name) { return name; };
    const auto columnName = [&](const auto &name) { return foldColumns ? fold(name) : name; };
    for (auto i = star; i >= 2 && isSymbol(before[i - 1], ".") && ident(before[i - 2]); i -= 2) {
      stop();
      selected.push_back(relationName(before[i - 2].value));
    }
    columnListDetail = dorisReplacementStar ? "column replaced in the wildcard" : "column to exclude from the wildcard";
    expect = Expect::ColumnList;
    punctuationCompletion = true;
    if (isDorisGrammar(options.language.extension)) {
      dorisWildcardColumns(selected);
      return true;
    }
    std::unordered_set<std::string> used;
    if (wildcardExclusionOpening)
      for (auto i = *wildcardExclusionOpening + 1; i < before.size(); ++i) {
        stop();
        if (ident(before[i])) used.insert(columnName(before[i].value));
      }
    const auto matches = [&](const ModelTable &table) {
      if (selected.empty()) return true;
      if (!table.alias.empty()) return selected.size() == 1 && relationName(table.alias) == selected.front();
      return selected.size() <= table.name.size() &&
          std::equal(selected.begin(), selected.end(), table.name.rbegin(),
                     [&](const auto &a, const auto &b) { return a == relationName(b); });
    };
    const auto columns = [&](const ModelTable &table) {
      if (!table.definition || !matches(table)) return;
      for (const auto &column : table.definition->columns) {
        stop();
        if (used.count(columnName(column.name))) continue;
        if (listColumns.size() >= options.maxCatalogEntries) {
          result.truncated = true;
          break;
        }
        listColumns.push_back(column.name);
      }
    };
    if (cursorQuery)
      for (const auto &table : cursorQuery->tables) columns(table);
    else
      for (const auto &relation : visible) columns(relation.table);
    return true;
  }
  void dorisStructChoices() {
    const auto &row = *dorisStructCompletion;
    std::map<std::string, std::size_t> counts;
    const auto count = std::min<std::size_t>(options.maxCatalogEntries, row.fields.size());
    if (count < row.fields.size()) result.truncated = true;
    for (std::size_t i = 0; i < count && i < row.names.size(); ++i) {
      stop();
      ++counts[asciiUpper(row.names[i])];
    }
    for (std::size_t i = 0; i < count; ++i) {
      stop();
      const auto info = std::string("Doris STRUCT · ") + valueTypeName(valueCategory(row.fields[i]));
      if (i < row.names.size() && !row.names[i].empty() && counts[asciiUpper(row.names[i])] == 1) {
        const auto &name = row.names[i];
        std::string insert;
        if (dorisKeyArgument) {
          // Brackets and ELEMENT_AT expect a string constant. A dotted
          // member instead uses the connection's identifier quote mode.
          insert += '\'';
          for (const auto ch : name) {
            if (ch == '\'' || (ch == '\\' && !options.language.mysqlNoBackslashEscapes)) insert += ch;
            insert += ch;
          }
          insert += '\'';
        } else insert = spelling(name, quotedPrefix);
        add(name, insert, info, CompletionKind::Column, 165);
      }
      if (dorisKeyArgument && prefix.empty()) {
        const auto position = std::to_string(i + 1);
        add(position, position, info, CompletionKind::Column, 140);
      }
    }
  }

  void clickHouseTupleChoices() {
    if (clickHouseTupleCompletion->kind == StructuredTypeKind::Map) {
      std::size_t count = 0;
      for (const std::string name : {"keys", "values"}) {
        if (count++ >= options.maxCatalogEntries) { result.truncated = true; break; }
        add(name, spelling(name, quotedPrefix), "ClickHouse Map · Array", CompletionKind::Column, 165);
      }
      return;
    }
    const auto &row = *clickHouseTupleCompletion;
    for (std::size_t i = 0; i < row.fields.size(); ++i) {
      if (i >= options.maxCatalogEntries) {
        result.truncated = true;
        break;
      }
      stop();
      const auto info = std::string("ClickHouse Tuple · ") + valueTypeName(valueCategory(row.fields[i]));
      if (i < row.names.size() && !row.names[i].empty()) {
        const auto &name = row.names[i];
        auto insert = spelling(name, quotedPrefix);
        if (clickHouseTupleArgument) {
          // tupleElement(tuple, 'name') takes a string, not a column.
          insert = "'";
          for (const char ch : name) {
            if (ch == '\\' || ch == '\'') insert += '\\';
            insert += ch;
          }
          insert += '\'';
        }
        add(name, insert, info, CompletionKind::Column, 165);
      }
      if (!quotedPrefix && prefix.empty()) {
        const auto ordinal = std::to_string(i + 1);
        add(ordinal, ordinal, info, CompletionKind::Column, 145);
      }
    }
  }

  bool clickHouseSettingsGrammar() {
    if (options.language.extension != SqlExtension::ClickHouse ||
        quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    // Use the dialect parser's cursor slot. Commas inside maps, typed
    // parameters and subqueries must not start another setting.
    if (!nameSite.clickHouseSettingKeys && !nameSite.clickHouseSettingValue && !nameSite.clickHouseSubstitutionName &&
        !nameSite.clickHouseSettingType && !nameSite.clickHouseSourceSlot && !nameSite.clickHouseFormatName)
      return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const auto parameterChoices = [&](bool assignment, bool equals) {
      if (nameSite.clickHouseSubstitutions.empty()) return;
      std::size_t statementBegin = 0;
      for (auto i = before.size(); i; --i) {
        if ((i & 255u) == 0) stop();
        if (isSymbol(before[i - 1], ";")) {
          statementBegin = before[i - 1].range.end - base;
          break;
        }
      }
      for (const auto &[parameter, origin] : nameSite.clickHouseSubstitutions) {
        if (origin.begin < statementBegin) continue;
        if (!assignment) {
          add(parameter, parameter, "ClickHouse parameter", CompletionKind::Variable, 160);
          continue;
        }
        const auto key = "param_" + parameter;
        const auto &used = *nameSite.clickHouseSettingKeys;
        if (!used.count(key))
          add(key, key + (equals ? "" : " = "), "ClickHouse parameter", CompletionKind::Keyword, 160);
      }
    };
    if (nameSite.clickHouseSubstitutionName) {
      parameterChoices(false, false);
    } else if (nameSite.clickHouseFormatName) {
      for (const auto *name : {"JSON", "JSONEachRow", "JSONCompact", "TabSeparated", "TSV", "CSV", "CSVWithNames",
                              "PrettyCompact", "Vertical", "Native", "Parquet", "Arrow", "RowBinary"})
        add(name, name, "ClickHouse FORMAT", CompletionKind::Keyword, 150);
    } else if (nameSite.clickHouseSettingType) {
      const auto slot = *nameSite.clickHouseSettingType;
      const auto next = nextCompletionToken();
      const bool hasArgs = next != tokens.end() && isSymbol(*next, "(");
      if (slot == ClickHouseTypeSlot::RowLimit) {
        if (!hasArgs) {
          for (const auto *type : {"UInt64", "UInt32", "UInt16", "UInt8", "Int64", "Int32", "Int16", "Int8"})
            add(type, type, "ClickHouse LIMIT / OFFSET", CompletionKind::Keyword, 150);
        }
        return true;
      }
      const bool collection = slot == ClickHouseTypeSlot::Regular || slot == ClickHouseTypeSlot::MapKey;
      const bool nullable = slot == ClickHouseTypeSlot::Regular || slot == ClickHouseTypeSlot::DictionaryValue;
      const auto constructor = [&](std::string type, std::string arguments) {
        const auto insert = hasArgs ? type : type + "(" + arguments + ")";
        add(type, insert, "ClickHouse parameter type", CompletionKind::Keyword, 150,
            hasArgs ? std::string::npos : type.size() + 1, hasArgs ? 0 : arguments.size());
      };
      if (collection) {
        constructor("Array", "String");
        constructor("Map", "String, UInt64");
        constructor("Tuple", "String, UInt64");
        constructor("LowCardinality", "String");
      }
      if (nullable) constructor("Nullable", "String");
      constructor("FixedString", "16");
      constructor("DateTime64", "3");
      constructor("Decimal", "18, 2");
      for (const auto *decimal : {"Decimal32", "Decimal64", "Decimal128", "Decimal256"})
        constructor(decimal, "2");
      if (!hasArgs) {
        for (const auto *type : {"UInt64", "UInt32", "UInt16", "UInt8", "UInt128", "UInt256",
                                 "Int64", "Int32", "Int16", "Int8", "Int128", "Int256", "Float64",
                                 "Float32", "String", "Bool", "Date", "Date32", "UUID", "IPv4", "IPv6"})
          add(type, type, "ClickHouse parameter type", CompletionKind::Keyword, 150);
      }
      add("DateTime", "DateTime", "ClickHouse parameter type", CompletionKind::Keyword, 150);
    } else if (nameSite.clickHouseSettingKeys) {
      const auto &used = *nameSite.clickHouseSettingKeys;
      const auto next = nextCompletionToken();
      const bool hasEquals = next != tokens.end() && isSymbol(*next, "=");
      parameterChoices(true, hasEquals);
      for (const auto *name : {"max_threads", "max_execution_time", "max_memory_usage", "max_block_size",
                              "max_rows_to_read", "max_result_rows", "join_algorithm", "join_use_nulls",
                              "join_default_strictness", "optimize_read_in_order", "cast_keep_nullable",
                              "use_query_cache", "session_timezone", "async_insert", "wait_for_async_insert",
                              "insert_deduplicate", "max_insert_block_size", "insert_quorum"}) {
        if (used.count(name)) continue;
        add(name, std::string(name) + (hasEquals ? "" : " = "), "ClickHouse SETTINGS", CompletionKind::Keyword, 150);
      }
    } else if (nameSite.clickHouseSettingValue) {
      const auto &name = *nameSite.clickHouseSettingValue;
      if (name.compare(0, 6, "param_") != 0) keywordChoices = {"DEFAULT"};
      if (name == "join_use_nulls" || name == "optimize_read_in_order" || name == "cast_keep_nullable" ||
          name == "use_query_cache" || name == "async_insert" || name == "wait_for_async_insert" ||
          name == "insert_deduplicate") keywordChoices.insert(keywordChoices.end(), {"TRUE", "FALSE"});
      if (name == "join_algorithm") {
        for (const auto *value : {"auto", "hash", "parallel_hash", "grace_hash", "partial_merge", "full_sorting_merge", "direct"})
          add(value, std::string("'") + value + "'", "ClickHouse join_algorithm", CompletionKind::Keyword, 150);
      }
    } else {
      keywordChoices = std::move(nameSite.keywords);
    }
    return true;
  }
  bool selectContinuationGrammar(bool historicalAlias = false) {
    if (before.size() < 2 || parameterPrefix ||
        (!qualifier.empty() && dialect != Dialect::Oracle)) return false;
    // Read the nearest query block to the left of the cursor. Completed
    // nested expressions are opaque, and an unmatched '(' ends this block.
    std::vector<const Token *> terms;
    std::size_t closed = 0;
    bool foundSelect = false;
    for (std::size_t i = before.size(), scanned = 0; i && scanned < 384; --i, ++scanned) {
      if ((scanned & 63u) == 0) stop();
      const auto &t = before.at(i - 1);
      if (t.kind == TokenKind::Symbol && t.value == ")") {
        if (!closed) terms.push_back(&t);
        ++closed;
        continue;
      }
      if (t.kind == TokenKind::Symbol && t.value == "(") {
        if (!closed) break;
        --closed;
        continue;
      }
      if (closed) continue;
      if (t.kind == TokenKind::Symbol && t.value == ";") break;
      terms.push_back(&t);
      if (t.kind == TokenKind::Word && fold(t.value) == "SELECT") {
        foundSelect = true;
        break;
      }
    }
    if (!foundSelect || terms.size() < 2) return false;
    std::reverse(terms.begin(), terms.end());
    const auto word = [&](std::size_t i) {
      return i < terms.size() && terms[i]->kind == TokenKind::Word ? fold(terms[i]->value) : std::string{};
    };
    const auto lastIndex = terms.size() - 1;
    const auto last = word(lastIndex);
    std::size_t head = 0;
    static const std::set<std::string> clauses{
        "FROM", "JOIN", "APPLY", "WHERE", "ON", "GROUP", "HAVING", "ORDER",
        "LIMIT", "OFFSET", "FETCH", "WINDOW", "UNION", "EXCEPT", "INTERSECT",
        "INTO", "FOR", "RETURNING", "QUALIFY", "CONNECT", "START", "USING"};
    using Wait = RowLockWaitGrammar;
    const auto locks = rowLockGrammar(dialect, options.language);
    const bool postgresRowLocks = locks.keyStrengths;
    const bool oracleHierarchy = dialect == Dialect::Oracle;
    const bool hierarchyGrammar = oracleHierarchy || dialect == Dialect::Exasol;
    const bool locksColumns = locks.targets == RowLockTargets::Columns;
    const bool oracleExtendedWait =
        featureStatus(dialect, options.language, SqlFeature::OracleExtendedRowLockWait) == FeatureStatus::Available;
    const bool legacyLocks = locks.legacyShare != Wait::Unavailable;
    const bool rowLocks = locks.update != Wait::Unavailable;
    const bool forShare = locks.share != Wait::Unavailable;
    const bool lockTargets = locks.targets != RowLockTargets::None;
    for (std::size_t i = 1; i <= lastIndex; ++i) {
      const auto token = word(i);
      if (dialect == Dialect::Db2 && token == "ORDER" && word(i + 1) == "OF") continue;
      if (((clauses.count(token) && (token != "APPLY" || dialect == Dialect::SQLServer ||
           (dialect == Dialect::Oracle && (word(i - 1) == "CROSS" || word(i - 1) == "OUTER")))) ||
           (legacyLocks && token == "LOCK")) &&
          terms[i-1]->value != ".") head = i;
    }
    const auto clause = word(head);
    if (historicalAlias) {
      // AS normally starts a new alias. Only a named FROM relation in
      // this query block can also introduce AS OF SYSTEM TIME here.
      if (clause != "FROM" || lastIndex < head + 2 || !ident(*terms[head + 1])) return false;
      for (auto i = head + 2; i < lastIndex; i += 2)
        if (!isSymbol(*terms[i], ".") || i + 1 == lastIndex || !ident(*terms[i + 1])) return false;
      keywordChoices = {"OF SYSTEM TIME"};
      expect = Expect::SelectContinuation;
      return true;
    }
    const auto &end = *terms.back();
    static const std::set<std::string> incomplete{
        "AS", "ALL", "DISTINCT", "TOP", "BY", "WHEN", "THEN", "ELSE", "CASE",
        "AND", "OR", "NOT", "IS", "LIKE", "ILIKE", "IN", "BETWEEN", "OVER", "FILTER"};
    const bool clickHouse = options.language.extension == SqlExtension::ClickHouse;
    const bool nativeModifier = clickHouse && clause == "FROM" && lastIndex > head + 1 &&
        (last == "ANY" || last == "ALL" || last == "GLOBAL") &&
        word(lastIndex - 1) != "AS" && !isSymbol(*terms[lastIndex - 1], ".") &&
        !isSymbol(*terms[lastIndex - 1], ",");
    const bool applyDialect = dialect == Dialect::SQLServer || dialect == Dialect::Oracle;
    const bool applySource = applyDialect && clause == "APPLY";
    const bool joinModifier = (clause == "FROM" || clause == "JOIN" || applySource) &&
        (nativeModifier || last == "LEFT" || last == "RIGHT" || last == "FULL" ||
         last == "INNER" || last == "CROSS" || last == "OUTER");
    const auto previous = word(lastIndex - 1);
    const auto &beforeEnd = *terms[lastIndex - 1];
    const bool wildcard = clause == "SELECT" && end.value == "*" &&
        (previous == "SELECT" || previous == "ALL" || previous == "DISTINCT" ||
         (beforeEnd.kind == TokenKind::Symbol && (beforeEnd.value == "." || beforeEnd.value == ",")));
    std::vector<std::string> choices;
    const auto extension = options.language.extension;
    const bool from = clause == "FROM" || clause == "JOIN";
    const bool namedTable = from && head + 1 <= lastIndex && !isSymbol(*terms[head + 1], ")");
    const auto findWord = [&](std::string_view spelling) {
      return std::find_if(terms.begin() + head + 1, terms.end(), [&](const auto *token) {
        return token->kind == TokenKind::Word && fold(token->value) == spelling;
      });
    };
    const auto hierarchyClauseWritten = [&](std::string_view first, std::string_view second) {
      for (std::size_t i = 1; i < lastIndex; ++i)
        if (word(i) == first && word(i + 1) == second) return true;
      return false;
    };
    const bool hasConnectBy = hierarchyGrammar && hierarchyClauseWritten("CONNECT", "BY");
    const bool hasStartWith = hierarchyGrammar && hierarchyClauseWritten("START", "WITH");
    const bool lockTarget = lockTargets && clause == "FOR" &&
        findWord("OF") != terms.end() &&
        (last == "OF" || isSymbol(end, ",") || (locksColumns && isSymbol(end, ".")));
    if ((quotedPrefix || !qualifier.empty()) && !lockTarget) return false;
    const bool postgresSample = dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(extension);
    const auto lockWaitChoices = [&](Wait mode) {
      std::vector<std::string> wait;
      if (mode >= Wait::Immediate) {
        wait = {"NOWAIT", "SKIP LOCKED"};
        if (locks.noWaitAlias) wait.push_back("NO_WAIT");
      }
      if (mode >= Wait::Integer) wait.push_back("WAIT");
      return wait;
    };
    const auto forWait = word(head + 1) == "SHARE" ? locks.share : locks.update;
    if (dialect == Dialect::SQLServer && clause == "FOR") {
      const auto format = word(head + 1);
      const auto mode = word(head + 2);
      if (head == lastIndex) choices = {"JSON", "XML", "BROWSE"};
      else if (format == "JSON" && head + 1 == lastIndex) choices = {"AUTO", "PATH"};
      else if (format == "XML" && head + 1 == lastIndex) choices = {"RAW", "AUTO", "EXPLICIT", "PATH"};
      else if (format == "XML" && last == "BINARY") choices = {"BASE64"};
      else if (format == "XML" && last == "ELEMENTS") choices = {"ABSENT", "XSINIL"};
      else if (!mode.empty() && isSymbol(end, ",") && (format == "JSON" || format == "XML")) {
        sqlServerSerializationList = true;
        const auto offer = [&](std::string candidate, std::string_view headWord) {
          if (findWord(headWord) == terms.end()) choices.push_back(std::move(candidate));
        };
        if (format == "JSON") {
          if (findWord("WITHOUT_ARRAY_WRAPPER") == terms.end()) offer("ROOT", "ROOT");
          if (findWord("ROOT") == terms.end()) offer("WITHOUT_ARRAY_WRAPPER", "WITHOUT_ARRAY_WRAPPER");
          offer("INCLUDE_NULL_VALUES", "INCLUDE_NULL_VALUES");
        } else {
          offer("ROOT", "ROOT");
          offer("TYPE", "TYPE");
          offer("BINARY BASE64", "BINARY");
          if (mode != "EXPLICIT") offer("ELEMENTS", "ELEMENTS");
          if (mode != "PATH" && findWord("XMLSCHEMA") == terms.end()) offer("XMLDATA", "XMLDATA");
          if ((mode == "AUTO" || mode == "RAW") && findWord("XMLDATA") == terms.end())
            offer("XMLSCHEMA", "XMLSCHEMA");
        }
      }
    } else if (rowLocks && clause == "FOR") {
      if (head == lastIndex) {
        choices = {"UPDATE"};
        if (forShare) choices.push_back("SHARE");
        if (postgresRowLocks) choices.insert(choices.end(), {"NO KEY UPDATE", "KEY SHARE"});
      } else if (postgresRowLocks && head + 1 == lastIndex && last == "NO") {
        choices = {"KEY UPDATE"};
      } else if (postgresRowLocks && head + 1 == lastIndex && last == "KEY") {
        choices = {"SHARE"};
      } else if (postgresRowLocks && head + 2 == lastIndex && previous == "NO" && last == "KEY") {
        choices = {"UPDATE"};
      } else if (last == "SKIP" && forWait >= Wait::Immediate) {
        choices = {"LOCKED"};
      } else if (oracleExtendedWait && last == "WAIT") {
        choices = {"FOREVER"};
      } else if (oracleExtendedWait && previous == "WAIT" && end.kind == TokenKind::Number &&
                 end.value.find_first_not_of("0123456789") == std::string::npos) {
        choices = {"SECONDS", "MILLISECONDS", "MICROSECONDS"};
      } else if (lockTarget) {
        expect = Expect::FixedKeywords;
        if (locksColumns) {
          columns();
          return true;
        }
        const auto offer = [&](const std::string &alias, const ModelTable &table) {
          if (alias.empty() || (postgresRowLocks &&
              (table.postgresFunction != PostgresRowFunction::None || table.postgresTableFunction ||
               (table.query && !table.name.empty()))))
            return;
          add(alias, spelling(alias, quotedPrefix), "relation in this SELECT", CompletionKind::Alias, 145);
          if (dialect == Dialect::TiDB && !table.name.empty() && table.name.back() != alias)
            add(table.name.back(), spelling(table.name.back(), quotedPrefix),
                "base table in this SELECT", CompletionKind::Table, 140);
        };
        if (cursorQuery)
          for (const auto &symbol : cursorQuery->scope.tables)
            offer(symbol.name, cursorQuery->tables.at(symbol.table));
        else
          for (const auto &relation : visible)
            offer(relation.alias, relation.table);
        return true;
      } else if (ident(end) && findWord("OF") != terms.end() &&
                 findWord("NOWAIT") == terms.end() && findWord("NO_WAIT") == terms.end() &&
                 findWord("LOCKED") == terms.end() && findWord("WAIT") == terms.end()) {
        choices = lockWaitChoices(forWait);
      } else if (findWord("OF") == terms.end() && (last == "UPDATE" || (last == "SHARE" && forShare))) {
        choices = lockWaitChoices(forWait);
        if (lockTargets) choices.insert(choices.begin(), "OF");
      }
    } else if (legacyLocks && clause == "LOCK") {
      if (head == lastIndex) choices = {"IN SHARE MODE"};
      else if (last == "IN") choices = {"SHARE MODE"};
      else if (last == "SHARE") choices = {"MODE"};
      else if (last == "MODE") choices = lockWaitChoices(locks.legacyShare);
      else if (locks.legacyShare >= Wait::Immediate && last == "SKIP") choices = {"LOCKED"};
    } else if (namedTable && postgresSample && last == "TABLESAMPLE") {
      choices = {"SYSTEM", "BERNOULLI"};
    } else if (namedTable && extension == SqlExtension::CockroachDb && last == "OF" &&
               previous == "AS") {
      choices = {"SYSTEM TIME"};
    } else if (namedTable && extension == SqlExtension::CockroachDb && last == "SYSTEM" &&
               previous == "OF" && lastIndex > 2 && word(lastIndex - 2) == "AS") {
      choices = {"TIME"};
    } else if (extension == SqlExtension::ClickHouse && clause == "LIMIT" &&
               head + 1 == lastIndex && end.kind == TokenKind::Number) {
      choices = {"BY", "OFFSET"};
    } else if (hierarchyGrammar && (clause == "CONNECT" || clause == "START") && head == lastIndex) {
      choices = {clause == "CONNECT" ? "BY" : "WITH"};
    } else if (oracleHierarchy && hasConnectBy && clause == "ORDER" && head + 1 == lastIndex && last == "SIBLINGS") {
      choices = {"BY"};
    } else if ((clause == "GROUP" || clause == "ORDER") && head == lastIndex) {
      choices = {"BY"};
      if (oracleHierarchy && hasConnectBy && clause == "ORDER" && !hierarchyClauseWritten("GROUP", "BY"))
        choices.push_back("SIBLINGS BY");
    } else if (joinModifier) {
      choices = {"JOIN"};
      if (applyDialect && last == "CROSS") choices.push_back("APPLY");
      if (applyDialect && last == "OUTER" && previous != "LEFT" && previous != "RIGHT" && previous != "FULL")
        choices = {"APPLY"};
      if (last == "LEFT" || last == "RIGHT" || last == "FULL") choices.push_back("OUTER JOIN");
      if (clickHouse && clause == "FROM") {
        const bool direction = previous == "LEFT" || previous == "RIGHT" || previous == "INNER" ||
                               previous == "OUTER" || previous == "FULL";
        if (nativeModifier && !direction) {
          choices.insert(choices.end(), {"LEFT JOIN", "RIGHT JOIN", "INNER JOIN"});
          if (last != "ANY") choices.push_back("FULL JOIN");
          if (last == "GLOBAL") choices.insert(choices.end(), {"ANY LEFT JOIN", "ALL INNER JOIN"});
        } else if (!nativeModifier && previous != "ANY" && previous != "ALL" &&
                   (last == "LEFT" || last == "RIGHT" || last == "INNER" || last == "FULL")) {
          if (last != "FULL") choices.push_back("ANY JOIN");
          choices.push_back("ALL JOIN");
        }
      }
    } else if (head == lastIndex || incomplete.count(last) ||
               (isInterSystemsSql(dialect) && last == "%STARTSWITH") ||
               (end.kind == TokenKind::Symbol && end.value != ")" && !wildcard)) {
      return false;
    } else if (clause == "SELECT") {
      choices = {"FROM"};
      if (wildcard && (extension == SqlExtension::DuckDb || extension == SqlExtension::StarRocks))
        choices.push_back("EXCLUDE");
      if (wildcard && (extension == SqlExtension::ClickHouse || isOlapExtension(extension)))
        choices.push_back("EXCEPT");
      if (wildcard && isDorisGrammar(extension)) choices.push_back("REPLACE");
      if (!wildcard && previous != "AS")
        choices.push_back("AS");
    } else if (clause == "JOIN") {
      bool requiresCondition = true;
      for (auto i = head; i && head - i < 4; --i) {
        const auto modifier = word(i - 1);
        if (modifier == "CROSS" || modifier == "NATURAL") requiresCondition = false;
        if (modifier != "LEFT" && modifier != "RIGHT" && modifier != "INNER" &&
            modifier != "FULL" && modifier != "OUTER") break;
      }
      if (requiresCondition) {
        choices = {"ON"};
        if (dialect != Dialect::SQLServer) choices.push_back("USING");
      }
    }
    if (choices.empty() && (clause == "FROM" || clause == "JOIN" || clause == "USING" || applySource)) {
      choices = {"WHERE", "JOIN", "LEFT JOIN", "INNER JOIN", "GROUP BY", "ORDER BY"};
    } else if (clause == "GROUP" && word(head + 1) == "BY") {
      choices = {"HAVING", "ORDER BY"};
    } else if (clause == "ORDER" && (word(head + 1) == "BY" ||
               (oracleHierarchy && hasConnectBy && word(head + 1) == "SIBLINGS" && word(head + 2) == "BY"))) {
      const bool inherited = nameSite.db2OrderSite == Db2OrderSite::AfterDesignator;
      if (!inherited && last != "ASC" && last != "DESC" && last != "FIRST" && last != "LAST")
        choices = {"ASC", "DESC"};
      if (!inherited && (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::Db2) &&
          last != "FIRST" && last != "LAST") {
        choices.push_back("NULLS FIRST");
        choices.push_back("NULLS LAST");
      }
    }
    bool finishedPredicate = false;
    const bool hierarchyPredicate = hierarchyGrammar && (clause == "CONNECT" || clause == "START");
    if (clause == "WHERE" || clause == "HAVING" || clause == "ON" || hierarchyPredicate) {
      static const std::set<std::string_view> signs{"=", "!=", "<>", "<", ">", "<=", ">=", "<=>"};
      bool pendingBetween = false;
      for (std::size_t i = head + 1; i < lastIndex; ++i) {
        const auto current = word(i);
        if (current == "BETWEEN") {
          pendingBetween = true;
          finishedPredicate = false;
        } else if (pendingBetween && current == "AND") {
          pendingBetween = false;
          finishedPredicate = true;
        } else if (current == "AND" || current == "OR") {
          finishedPredicate = false;
        } else if (current == "IS" || current == "LIKE" || current == "ILIKE" ||
                   (isInterSystemsSql(dialect) && (current == "%STARTSWITH" || isSymbol(*terms[i], "["))) ||
                   current == "IN" || (terms[i]->kind == TokenKind::Symbol && signs.count(terms[i]->value))) {
          finishedPredicate = true;
        }
      }
      if (isInterSystemsSql(dialect) && !prefix.empty() && prefix.front() == '%' &&
          !pendingBetween && !finishedPredicate && !quotedPrefix && qualifier.empty())
        choices.push_back("%STARTSWITH");
      if (pendingBetween) choices = {"AND"};
      else if (finishedPredicate || last == "TRUE" || last == "FALSE") {
        choices = {"AND", "OR"};
        if (clause == "ON") choices.insert(choices.end(), {"JOIN", "LEFT JOIN", "WHERE"});
        if (clause != "HAVING") choices.push_back("GROUP BY");
        choices.push_back("ORDER BY");
      }
    }
    if (applyDialect && !joinModifier && std::find(choices.begin(), choices.end(), "JOIN") != choices.end())
      choices.insert(choices.end(), {"CROSS APPLY", "OUTER APPLY"});
    // Closed argument lists in terms are represented by a single ')' token.
    // A qualified user function named OPENJSON must not acquire a WITH schema.
    if (dialect == Dialect::SQLServer && (from || applySource) && lastIndex == head + 2 &&
        word(head + 1) == "OPENJSON" && isSymbol(end, ")") &&
        sqlServerRowFunctionStatus(SqlServerRowFunction::OpenJson, options.language) == FeatureStatus::Available)
      choices.insert(choices.begin(), "WITH");
    if (clickHouse && !joinModifier && !choices.empty() &&
        (clause == "SELECT" || clause == "FROM" || clause == "ORDER" || clause == "GROUP" ||
         clause == "LIMIT" || clause == "OFFSET" || clause == "USING" || finishedPredicate) &&
        findWord("SETTINGS") == terms.end()) {
      choices.push_back("SETTINGS");
      if (findWord("FORMAT") == terms.end() && terms.front() == &before.front()) choices.push_back("FORMAT");
    }
    if (clickHouse && !joinModifier && std::find(choices.begin(), choices.end(), "JOIN") != choices.end())
      choices.insert(choices.end(), {"ANY LEFT JOIN", "LEFT ANY JOIN", "ALL INNER JOIN", "GLOBAL LEFT JOIN"});
    if (dialect == Dialect::Teradata && !joinModifier &&
        (from || clause == "USING" || clause == "GROUP" || clause == "QUALIFY" || finishedPredicate)) {
      const auto blocked = [](const Token *token) {
        if (token->kind != TokenKind::Word) return false;
        const auto word = fold(token->value);
        return word == "TOP" || word == "SAMPLE" || word == "CUBE" || word == "ROLLUP" || word == "GROUPING";
      };
      if (std::none_of(terms.begin(), terms.end(), blocked)) choices.push_back("SAMPLE");
    }
    if (hierarchyGrammar && !joinModifier && (from || clause == "USING" ||
        ((clause == "WHERE" || clause == "ON" || hierarchyPredicate) && finishedPredicate))) {
      if (!hasStartWith) choices.push_back("START WITH");
      if (!hasConnectBy) choices.push_back("CONNECT BY");
      if (oracleHierarchy && hasConnectBy) choices.push_back("ORDER SIBLINGS BY");
    }
    if (rowFunctionEndsAt(before.size()))
      choices.insert(choices.begin(),"WITH ORDINALITY");
    if (!joinModifier && namedTable) {
      const bool relationName = ident(end) && last != "AS";
      if (extension == SqlExtension::ClickHouse) {
        const bool sampled = findWord("SAMPLE") != terms.end();
        if (relationName && !sampled) {
          choices.insert(choices.begin(), "SAMPLE");
          if (findWord("FINAL") == terms.end()) choices.insert(choices.begin(), "FINAL");
        }
        if (sampled && end.kind == TokenKind::Number)
          choices.insert(choices.begin(), "OFFSET");
      } else if (postgresSample) {
        const auto sample = findWord("TABLESAMPLE");
        if (relationName && sample == terms.end()) choices.push_back("TABLESAMPLE");
        if (sample != terms.end() && isSymbol(end, ")") && findWord("REPEATABLE") == terms.end())
          choices.insert(choices.begin(), "REPEATABLE");
      } else if (extension == SqlExtension::CockroachDb && relationName &&
                 findWord("SYSTEM") == terms.end() && !isSymbol(end, ")")) {
        choices.insert(choices.begin(), "AS OF SYSTEM TIME");
      }
    }
    const bool page = !joinModifier && (clause == "FROM" || clause == "USING" ||
        ((clause == "GROUP" || clause == "ORDER") && word(head + 1) == "BY"));
    if (page) {
      if (mysql(dialect) || dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite || dialect == Dialect::H2)
        choices.push_back("LIMIT");
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        choices.push_back("FETCH FIRST");
      if (dialect == Dialect::SQLServer && clause == "ORDER") choices.push_back("OFFSET");
    }
    if (dialect == Dialect::Db2 && !joinModifier &&
        (page || clause == "FETCH" || ((clause == "WHERE" || clause == "HAVING") && finishedPredicate))) {
      if (clause != "FETCH") choices.insert(choices.end(), {"OFFSET", "FETCH FIRST", "LIMIT"});
      choices.insert(choices.end(), {"FOR READ ONLY", "OPTIMIZE FOR", "WITH UR", "WITH CS", "WITH RS", "WITH RR"});
    }
    if (dialect == Dialect::Oracle && options.language.oracleAtLeast(12) &&
        (page || (!joinModifier && (clause == "WHERE" || clause == "HAVING") && finishedPredicate)))
      choices.insert(choices.end(), {"OFFSET", "FETCH FIRST"});
    if (rowLocks && !joinModifier &&
        (clause == "FROM" || clause == "USING" || clause == "LIMIT" ||
         ((postgresRowLocks || dialect == Dialect::H2) && (clause == "OFFSET" || clause == "FETCH")) ||
         (clause == "WHERE" && finishedPredicate) ||
         (clause == "ORDER" && word(head + 1) == "BY"))) {
      choices.push_back("FOR UPDATE");
      if (forShare) choices.push_back("FOR SHARE");
      if (legacyLocks) choices.push_back("LOCK IN SHARE MODE");
      if (postgresRowLocks) choices.insert(choices.end(), {"FOR NO KEY UPDATE", "FOR KEY SHARE"});
    }
    if (dialect == Dialect::SQLServer && !joinModifier &&
        (clause == "FROM" || applySource || clause == "FETCH" || clause == "OFFSET" ||
         (clause == "WHERE" && finishedPredicate) || (clause == "ORDER" && word(head + 1) == "BY")))
      choices.insert(choices.end(), {"FOR JSON PATH", "FOR XML PATH", "FOR BROWSE"});
    if (sqlServerNamedWindowCompletion() && !joinModifier &&
        (from || applySource || ((clause == "WHERE" || clause == "HAVING") && finishedPredicate) ||
         (clause == "GROUP" && word(head + 1) == "BY")))
      choices.push_back("WINDOW");
    if (hasFeatureGrammar({dialect, extension}, SqlFeature::Qualify) && !joinModifier &&
        (from || clause == "USING" || clause == "WHERE" || clause == "HAVING" ||
         clause == "WINDOW" || (clause == "ON" && finishedPredicate) ||
         (clause == "GROUP" && word(head + 1) == "BY")))
      choices.push_back("QUALIFY");
    const auto nextToken = std::lower_bound(tokens.begin(), tokens.end(), result.replacement.end,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto next = std::find_if(nextToken, tokens.end(), [](const Token &token) {
      return token.kind != TokenKind::Comment;
    });
    if (next != tokens.end() && next->kind == TokenKind::Word) {
      const auto nextWord = fold(next->value);
      choices.erase(std::remove_if(choices.begin(), choices.end(), [&](const auto &choice) {
        return choice.substr(0,choice.find(' ')) == nextWord;
      }), choices.end());
    }
    const auto typed = fold(prefix);
    if (choices.empty() || (!typed.empty() && std::none_of(choices.begin(), choices.end(),
        [&](const auto &choice) { return choice.rfind(typed, 0) == 0; }))) return false;
    keywordChoices = std::move(choices);
    expect = Expect::SelectContinuation;
    return true;
  }
  bool dorisWildcardContinuation() {
    if (!isDorisGrammar(options.language.extension) || before.empty() || quotedPrefix ||
        parameterPrefix || !qualifier.empty() || !isSymbol(before.back(), ")")) return false;
    const auto opening = openingParenthesis(before.size() - 1);
    if (!opening || *opening < 2) return false;
    const auto modifier = *opening - 1;
    const bool replaces = wordAt(before, modifier, "REPLACE");
    if (!replaces && !wordAt(before, modifier, "EXCEPT")) return false;
    const auto other = replaces ? "EXCEPT" : "REPLACE";
    const auto star = wildcardModifierStar(modifier, other);
    if (!star) return false;
    const auto typed = fold(prefix);
    if (std::string_view("FROM").substr(0, typed.size()) != typed &&
        (*star + 1 != modifier || std::string_view(other).substr(0, typed.size()) != typed)) return false;
    keywordChoices = {"FROM"};
    if (*star + 1 == modifier) keywordChoices.push_back(other);
    const auto next = nextCompletionToken();
    if (next != tokens.end() && next->kind == TokenKind::Word) {
      const auto following = fold(next->value);
      keywordChoices.erase(std::remove(keywordChoices.begin(), keywordChoices.end(), following), keywordChoices.end());
    }
    if (keywordChoices.empty()) return false;
    expect = Expect::SelectContinuation;
    return true;
  }
  AliasClause aliasClauseAtCursor() {
    if (!cursorQuery || cursorQuery->kind != StatementKind::Select ||
        !qualifier.empty() || parameterPrefix) return AliasClause::None;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    const auto isMarker = [&](const auto &expr) {
      return expr.kind == ExprKind::Name && expr.name.size() == 1 &&
             expr.name.front() == identifierMarker;
    };
    const auto markerExpression = [&](ExprId root) {
      const auto &top = cursorQuery->expressions.at(root);
      if (isMarker(top)) return true;
      if (!mysql(dialect)) return false;
      // MySQL can resolve SELECT aliases inside scalar expressions. Follow
      // operands in this query only, never window keys or aggregate inputs.
      const auto at = routineQueryContext ? result.replacement.begin : result.replacement.begin - base;
      if (at < top.origin.begin || at >= top.origin.end) return false;
      std::vector<ExprId> work{root};
      while (!work.empty()) {
        stop();
        const auto &expr = cursorQuery->expressions.at(work.back());
        work.pop_back();
        if (isMarker(expr)) return true;
        if (at < expr.origin.begin || at >= expr.origin.end || expr.window || expr.kind == ExprKind::Window)
          continue;
        const auto kind = callKind(expr, dialect);
        if (kind == RoutineKind::Aggregate || kind == RoutineKind::Window) continue;
        work.insert(work.end(), expr.operands.begin(), expr.operands.end());
      }
      return false;
    };
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::Qualify) && cursorQuery->qualify) {
      const auto &predicate = cursorQuery->expressions.at(cursorQuery->qualify);
      const auto at = result.replacement.begin - base;
      if (predicate.origin.begin <= at && at < predicate.origin.end) return AliasClause::Qualify;
    }
    for (const auto &order : cursorQuery->orderBy)
      if (markerExpression(order.expression)) return AliasClause::OrderBy;
    for (const auto id : cursorQuery->distinctOn)
      if (markerExpression(id)) return AliasClause::OrderBy;
    const bool oracleGrouping =
        featureStatus(dialect, options.language, SqlFeature::OracleGroupingAliases) == FeatureStatus::Available;
    if (mysql(dialect) && cursorQuery->having && markerExpression(cursorQuery->having))
      return AliasClause::Having;
    if (oracleGrouping && cursorQuery->having) {
      const auto &predicate = cursorQuery->expressions.at(cursorQuery->having);
      const auto at = result.replacement.begin - base;
      if (predicate.origin.begin <= at && at < predicate.origin.end) return AliasClause::Having;
    }
    if (oracleGrouping || dialect == Dialect::PostgreSQL || mysql(dialect) || dialect == Dialect::SQLite)
      for (auto group : cursorQuery->groupBy)
        if (markerExpression(group)) return AliasClause::GroupBy;
    return AliasClause::None;
  }
  bool starRocksQualifyGrammar() {
    if (options.language.extension != SqlExtension::StarRocks || before.empty()) return false;
    if (cursorQuery && cursorQuery->qualify) {
      const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
      for (const auto &order : cursorQuery->orderBy) {
        std::vector<ExprId> work{order.expression};
        while (!work.empty()) {
          stop();
          const auto &expr = cursorQuery->expressions.at(work.back());
          work.pop_back();
          if (expr.kind == ExprKind::Name && !expr.name.empty() && expr.name.back() == identifierMarker) {
            expect = Expect::ColumnList;
            punctuationCompletion = true;
            columnListDetail = "projected column after QUALIFY";
            if (qualifier.empty())
              for (const auto &projection : cursorQuery->projections) {
                stop();
                const auto &item = cursorQuery->expressions.at(projection.expression);
                if (item.kind == ExprKind::Name && !item.name.empty())
                  listColumns.push_back(projection.alias.empty() ? item.name.back() : projection.alias);
              }
            return true;
          }
          work.insert(work.end(), expr.operands.begin(), expr.operands.end());
        }
      }
    }
    if (quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    const auto last = before.size() - 1;
    if (wordAt(before, last, "QUALIFY")) {
      expect = Expect::Expression;
      punctuationCompletion = true;
      return true;
    }
    if (!isSymbol(before[last], ")")) return false;
    const auto open = openingParenthesis(last);
    if (!open || !*open) return false;
    if (*open >= 2 && wordAt(before, *open - 2, "QUALIFY") && *open + 1 == last &&
        (wordAt(before, *open - 1, "ROW_NUMBER") || wordAt(before, *open - 1, "RANK") ||
         wordAt(before, *open - 1, "DENSE_RANK"))) {
      keywordChoices = {"OVER"};
    } else if (*open >= 5 && wordAt(before, *open - 1, "OVER") &&
               wordAt(before, *open - 5, "QUALIFY") && prefix.empty()) {
      keywordChoices = {"= 1", "<= 1", ">= 1"};
    } else {
      return false;
    }
    const auto next = nextCompletionToken();
    if (next != tokens.end() && (wordAt(tokens, std::size_t(next - tokens.begin()), "OVER") ||
        (next->kind == TokenKind::Symbol && next->value != ";" && next->value != ")")))
      return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    return true;
  }
  bool caseGrammar() {
    if (caseFrames.empty()) return false;
    expect=Expect::Expression;
    if (quotedPrefix || parameterPrefix || !qualifier.empty()) return true;
    const auto &frame=caseFrames.back();
    const auto &tail=before.back();
    static const std::set<std::string> operators{
        "AND","OR","NOT","IS","LIKE","ILIKE","BETWEEN","IN","COLLATE","FROM","DISTINCT","AT"};
    const bool complete=frame.anchor+1<before.size() &&
        !(isInterSystemsSql(dialect) && wordAt(before,before.size()-1,"%STARTSWITH")) &&
        ((ident(tail) && (tail.kind==TokenKind::Identifier || !operators.count(fold(tail.value)))) ||
         tail.kind==TokenKind::Number || tail.kind==TokenKind::String || tail.kind==TokenKind::Parameter ||
         isSymbol(tail,")") || isSymbol(tail,"]"));
    const auto next=nextCompletionToken();
    const auto offer=[&](const char *keyword) {
      if (next==tokens.end() || next->kind!=TokenKind::Word || fold(next->value)!=keyword)
        add(keyword,keyword,"CASE expression",CompletionKind::Keyword,175);
    };
    if (frame.phase==CasePhase::Subject && (complete || frame.anchor+1==before.size()))
      offer("WHEN");
    else if (complete && frame.phase==CasePhase::Condition && !frame.pendingBetween) {
      if (isInterSystemsSql(dialect) && !prefix.empty() && prefix.front() == '%') offer("%STARTSWITH");
      offer("THEN");
    }
    else if (complete && frame.phase==CasePhase::Result) {
      offer("WHEN");
      offer("ELSE");
      offer("END");
    } else if (complete && frame.phase==CasePhase::Fallback)
      offer("END");
    return true;
  }
  bool namedCallArgumentGrammar() {
    const bool tsql = dialect == Dialect::SQLServer;
    const auto &context = routineQueryContext ? *routineQueryContext : names;
    bool tableInput = false;
    const auto tableValues = [&](const std::shared_ptr<const TableDefinition> &type) {
      tableInput = true;
      const auto &tables = context.sqlServerTables ? context.sqlServerTables : routine.sqlServerLocalTables;
      if (!tables) return;
      for (const auto &entry : *tables) {
        stop();
        if (!entry.declaredType && !entry.readOnly) continue;
        if (type && entry.declaredType && !sqlServerSameTableType(catalog, *type, *entry.declaredType)) continue;
        const auto &name = entry.name();
        add(name, name, "table-valued argument", CompletionKind::Variable, 154,
            std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, std::string_view(name).substr(1));
      }
    };
    const auto execValue = [&] {
      expect = tableInput ? Expect::FixedKeywords : Expect::ScalarVariable;
      punctuationCompletion = true;
      if (!parameterPrefix && !quotedPrefix) {
        if (!tableInput) add("NULL", "NULL", "null argument", CompletionKind::Keyword, 130);
        add("DEFAULT", "DEFAULT", "use the routine's default argument", CompletionKind::Keyword, 130);
      }
    };
    if (!nameSite.callArgument || (!tsql && parameterPrefix) || !qualifier.empty()) {
      if (!nameSite.sqlServerExecValue) return false;
      execValue();
      return true;
    }
    const auto &site = *nameSite.callArgument;
    if (site.routine.empty()) return false;
    const auto positional = site.index - site.precedingNames.size();
    const bool valueSlot = site.sqlServerValueParameter.has_value() || (!site.associationPresent && site.precedingNames.empty());
    const auto compareParameter = [&](std::string_view left, std::string_view right) {
      return context.sqlServerScalarCaseSensitive == true ? left == right : asciiUpper(left) == asciiUpper(right);
    };
    if (const auto &formals = site.sqlServerDynamicFormals) {
      const auto key = [&](std::string_view name) {
        return context.sqlServerScalarCaseSensitive == true ? std::string(name) : asciiUpper(name);
      };
      if (valueSlot) {
        for (std::size_t i = 0; i < formals->size(); ++i) {
          const auto &formal = (*formals)[i];
          const auto spelling = std::string_view(formal.name).substr(1);
          if (!(site.sqlServerValueParameter ? compareParameter(spelling, *site.sqlServerValueParameter)
                                           : i + 2 == site.index)) continue;
          if (formal.readOnly) {
            auto scope = context;
            if (site.routine.size() == 3 && scope.database != site.routine.front()) {
              scope.database = site.routine.front();
              scope.schema.clear();
            }
            const auto type = catalog ? catalog->findSqlServerType(scope, formal.typeParts) : std::nullopt;
            tableValues(type ? type->sqlServerTableType : nullptr);
          }
          break;
        }
        if (site.sqlServerValueParameter) {
          execValue();
          return true;
        }
      }
      std::unordered_set<std::string> supplied;
      for (const auto &name : site.precedingNames) supplied.insert(key(name));
      for (std::size_t i = positional - 2; i < formals->size(); ++i) {
        stop();
        const auto &formal = (*formals)[i];
        if (supplied.count(key(std::string_view(formal.name).substr(1)))) continue;
        auto detail = formal.typeName;
        if (formal.output) detail += " OUTPUT";
        if (formal.readOnly) detail += " READONLY";
        add(formal.name, formal.name + (site.associationPresent ? "" : " = "), detail,
            CompletionKind::RoutineParameter, 150, std::string::npos, 0, result.replacement,
            formal.name.substr(1));
      }
      punctuationCompletion = true;
      if (site.associationPresent || !site.precedingNames.empty()) expect = Expect::FixedKeywords;
      else execValue();
      return true;
    }
    const bool damengModule = options.language.extension == SqlExtension::Dameng && site.procedure;
    const auto callable = [&](const RoutineDefinition &routine) {
      return routine.procedure == site.procedure || (damengModule && damengModuleFunction(routine)) ||
          (tsql && !routine.procedure && (routine.kind == RoutineKind::Scalar || routine.kind == RoutineKind::Unknown));
    };
    bool offered = false;
    bool knownRoutine = false;
    const auto offer = [&](const RoutineDefinition &routine) {
      if (!site.procedure && options.language.extension == SqlExtension::Dameng &&
          context.environment == SemanticEnvironment::Sql && damengOutputSignature(routine)) return;
      if (!callable(routine)) return;
      knownRoutine = true;
      if (!routine.parameters) return;
      const auto &parameters = *routine.parameters;
      if (routine.oracleRecordType && !options.language.oracleAtLeast(18)) return;
      if (routine.oracleRecordType && !quotedPrefix && options.language.oracleAtLeast(21) &&
          positional + site.precedingNames.size() < parameters.size() && !site.precedingNames.count("OTHERS")) {
        add("OTHERS", site.associationPresent ? "OTHERS" : "OTHERS => ",
            "initialize remaining record fields", CompletionKind::Keyword, 140);
        offered = true;
      }
      if (tsql && valueSlot) {
        for (std::size_t i = 0; i < parameters.size(); ++i) {
          const auto &parameter = parameters[i];
          if (!(site.sqlServerValueParameter ? compareParameter(parameter.name, *site.sqlServerValueParameter)
                                            : i == site.index)) continue;
          if (parameter.sqlServerReadOnly) tableValues(parameter.sqlServerTableType);
          break;
        }
        if (site.sqlServerValueParameter || !site.procedure) return;
      }
      for (std::size_t i = positional; i < parameters.size(); ++i) {
        const auto &parameter = parameters[i];
        if (parameter.name.empty() || site.precedingNames.count(parameter.name) ||
            (parameter.variadic && dialect == Dialect::PostgreSQL)) continue;
        const auto insert = tsql ? "@" + parameter.name : spelling(parameter.name, quotedPrefix);
        const auto association = site.associationPresent ? "" : tsql ? " = " : " => ";
        add(tsql ? insert : parameter.name, insert + association,
            routine.oracleRecordType ? "record initializer field" :
                parameter.damengMode ? std::string(*parameter.damengMode == ParameterMode::In ? "IN" :
                    *parameter.damengMode == ParameterMode::Out ? "OUT" : "IN OUT") +
                    (parameter.typeName.empty() ? "" : " " + parameter.typeName) +
                    (parameter.hasDefault ? " · optional" : "") :
                parameter.sqlServerReadOnly ? parameter.typeName + " READONLY" :
                parameter.hasDefault ? "optional routine parameter" : "routine parameter",
            routine.oracleRecordType ? CompletionKind::Column : CompletionKind::RoutineParameter, 145, std::string::npos, 0, result.replacement, parameter.name);
        offered = true;
      }
    };
    if (site.routine.size() <= 3) {
      const auto &name = site.routine;
      const auto &schema = name.size() >= 2 ? name[name.size() - 2] : context.schema;
      const auto &database = name.size() == 3 ? name.front() : context.database;
      bool localFound = false;
      if (dialect == Dialect::Oracle && context.environment != SemanticEnvironment::Sql)
        for (const auto &routine : context.routines)
          if (oracleLocalRoutineMatches(routine, name)) {
            localFound = true;
            offer(routine);
          }
      if (!localFound)
        for (const auto &routine : context.routines)
          if (!routine.proceduralScope && (routine.packageName.empty()
              ? routine.database == database && key(routine.schema) == key(schema) &&
                key(routine.name) == key(name.back())
              : oraclePackagedRoutineMatches(context, routine, name)))
            offer(routine);
      if (!localFound && catalog) {
        for (const auto &routine : catalog->findRoutines(context, name, site.procedure))
          offer(routine);
        if (tsql || damengModule)
          for (const auto &routine : catalog->findRoutines(context, name, false))
            offer(routine);
      }
    }
    if (!knownRoutine && dialect == Dialect::PostgreSQL && !site.procedure &&
        (site.routine.size() == 2 || postgresCatalogOperatorsFirst(context))) {
      const auto builtin = builtinOperator({dialect, options.language.extension}, site.routine,
          std::vector<bool>(site.routine.size(), true), site.index);
      if (builtin && builtin->nativeFormals) {
        RoutineDefinition signature;
        signature.parameters = builtin->nativeFormals;
        offer(signature);
      }
    }
    if (!offered && dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        !site.procedure && (site.routine.size() == 1 ||
            (site.routine.size() == 2 && site.routine.front() == "pg_catalog"))) {
      const auto &routine = site.routine.back();
      const bool normal = routine == "random_normal" && options.language.postgresAtLeast(16);
      if (normal || (routine == "random" && options.language.postgresAtLeast(17))) {
        const std::string_view parameters[] = {normal ? "mean" : "min", normal ? "stddev" : "max"};
        for (std::size_t i = positional; i < 2; ++i) {
          const std::string parameter(parameters[i]);
          if (site.precedingNames.count(parameter)) continue;
          add(parameter, spelling(parameter, quotedPrefix) + (site.associationPresent ? "" : " => "),
              normal ? "optional distribution parameter" : "inclusive range bound",
              CompletionKind::RoutineParameter, 145);
          offered = true;
        }
      }
    }
    punctuationCompletion |= offered;
    if (tsql && site.sqlServerValueParameter) {
      execValue();
      return true;
    }
    if (site.associationPresent || !site.precedingNames.empty()) {
      expect = Expect::FixedKeywords;
      return true;
    }
    if (tsql && (site.procedure || tableInput)) {
      execValue();
      return true;
    }
    return false;
  }

  bool executeModuleGrammar() {
    if (dialect != Dialect::SQLServer || parameterPrefix) return false;
    auto lead = qualifierStart();
    if (!lead) return false;
    const auto variable = [&](std::size_t at) {
      return at < before.size() && !before[at].value.empty() && before[at].value.front() == '@';
    };
    if (lead >= 3 && isSymbol(before[lead - 1], "=") && variable(lead - 2))
      lead -= 2;
    if (!wordAt(before, lead - 1, "EXEC") && !wordAt(before, lead - 1, "EXECUTE")) return false;
    if (lead > 1) {
      const auto i = lead - 2;
      if (!isSymbol(before[i], ";") && !wordAt(before, i, "BEGIN") &&
          !wordAt(before, i, "AS") && !wordAt(before, i, "ELSE")) return false;
    }
    expect = Expect::ExecuteModule;
    return true;
  }
  bool anchoredDeclarationGrammar() {
    if (routineSite.mariaDbAnchorType) {
      expect = Expect::Type;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        for (const auto *syntax : {"TYPE OF", "ROW TYPE OF"})
          add(syntax, syntax, "anchored declaration", CompletionKind::Keyword, 148);
        add("ROW", "ROW (field_name INT)", "declare record fields", CompletionKind::Snippet, 147, 5);
      }
      return true;
    }
    if (routineSite.mariaDbAnchorReference != TypeAnchor::None) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (parameterPrefix) return true;
      if (qualifier.size() <= 1) relations();
      if (routineSite.mariaDbAnchorReference == TypeAnchor::Type && catalog && !qualifier.empty()) {
        if (const auto table = catalog->findTable(names, qualifier))
          for (const auto &field : table->columns) {
            stop();
            add(field.name, spelling(field.name, quotedPrefix), "column type reference", CompletionKind::Column, 150);
          }
      }
      if (routineSite.anchorLocalAllowed && qualifier.empty()) variables();
      if (routineSite.anchorCursorAllowed && qualifier.empty()) cursorNames(false);
      return true;
    }
    if (routineSite.anchorSuffix) {
      expect = Expect::FixedKeywords;
      if (routineSite.anchorCanBeColumn) keywordChoices.push_back("TYPE");
      if (routineSite.anchorCanBeRow) keywordChoices.push_back("ROWTYPE");
      punctuationCompletion = true;
      return true;
    }
    if (!routineSite.declarationType) return false;
    expect = routineSite.oracleRefCursorReturn ? Expect::FixedKeywords : Expect::Type;
    if (!quotedPrefix && !parameterPrefix && qualifier.empty())
      for (const auto &word : routineSite.keywords)
        add(word, word, "declaration keyword", CompletionKind::Keyword, 150);
    if (dialect == Dialect::SQLServer) {
      punctuationCompletion = true;
      return true;
    }
    relations();
    if ((dialect == Dialect::Oracle || routine.ast.edbSpl) && !parameterPrefix) oracleLocalTypeNames();
    if (catalog && routine.ast.edbSpl && !parameterPrefix && !qualifier.empty() && qualifier.size() <= 2)
      for (const auto &type : catalog->findEdbPackageTypes(names, qualifier)) {
        stop();
        const bool record = type.kind == PackageDeclarationKind::RecordType;
        if (!routineSite.oracleRefCursorReturn || record)
          add(type.name, spelling(type.name, quotedPrefix), record ? "SPL package record type" : "SPL package REF CURSOR type",
              CompletionKind::Type, 151);
      }
    if (catalog && !qualifier.empty() && !routineSite.oracleRefCursorReturn) {
      if (const auto table = catalog->findTable(names, qualifier))
        for (const auto &field : table->columns) {
          stop();
          add(field.name, spelling(field.name, quotedPrefix), "column type reference",
              CompletionKind::Column, 150);
        }
    }
    if (routineSite.anchorLocalAllowed) variables();
    if (routineSite.anchorCursorAllowed) cursorNames(routineSite.oracleRefCursorReturn);
    return true;
  }
  bool mysqlHandlerGrammar() {
    const auto kind = nameSite.kind;
    if (kind != NameCompletionKind::MySqlHandlerName && kind != NameCompletionKind::MySqlHandlerIndex)
      return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix) return true;
    if (kind == NameCompletionKind::MySqlHandlerName) {
      if (!nameSite.mysqlHandlerAliasOnly) objects(CatalogObjectKind::Table);
      if (declarations && qualifier.empty())
        for (const auto &handler : declarations->mysqlHandlers(options.maxCatalogEntries)) {
          stop();
          add(handler.alias, spelling(handler.alias, quotedPrefix),
              "open HANDLER for " + handler.table.back(), CompletionKind::Alias, 147);
        }
      return true;
    }
    if (qualifier.empty()) {
      if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      if (declarations) {
        const auto active = declarations->mysqlHandler(nameSite.mysqlHandlerAlias);
        if (active && active->open) {
          std::set<std::string> offered;
          const auto offer = [&](const std::string &index) {
            if (offered.insert(key(index)).second)
              add(index, spelling(index, quotedPrefix || fold(index) == "PRIMARY" ||
                  fold(index) == "FIRST" || fold(index) == "NEXT"), "index on " + active->table.back(),
                  CompletionKind::Index, 144);
          };
          if (const auto table = catalog->findTable(names, active->table);
              table && table->primaryKeyKnown && !table->primaryKey.empty())
            offer("PRIMARY");
          for (const auto &index : catalog->listTableIndexes(names, active->table, options.maxCatalogEntries)) {
            stop();
            offer(index);
          }
        }
      }
    }
    return true;
  }
  bool postgresJsonPredicateGrammar() {
    using Site = PostgresJsonPredicateCompletion;
    const auto site = nameSite.postgresJsonPredicate;
    if (site == Site::None) return false;
    const bool acceptsKeyword = qualifier.empty() && !quotedPrefix && !parameterPrefix;
    if (site == Site::Operator) {
      if (acceptsKeyword)
        add("JSON", "JSON", "test JSON validity", CompletionKind::Keyword, 146);
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!acceptsKeyword) return true;
    const auto next = nextCompletionToken();
    const auto tail = next == tokens.end() ? std::string{} : fold(next->value);
    if (site == Site::Kind)
      keywordChoices = {"VALUE", "SCALAR", "ARRAY", "OBJECT"};
    if (site == Site::Kind || site == Site::Uniqueness) {
      if (tail == "UNIQUE") {
        keywordChoices.emplace_back("WITH");
        keywordChoices.emplace_back("WITHOUT");
      } else {
        keywordChoices.emplace_back("WITH UNIQUE KEYS");
        keywordChoices.emplace_back("WITHOUT UNIQUE KEYS");
      }
    }
    if (site == Site::UniqueKeyword)
      keywordChoices = {tail == "KEYS" ? "UNIQUE" : "UNIQUE KEYS"};
    if (site == Site::KeysKeyword && tail != "KEYS") keywordChoices = {"KEYS"};
    return true;
  }
  bool postgresJsonGrammar() {
    using Site = PostgresJsonCompletion;
    const auto site = nameSite.postgresJson;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::ResultType || site == Site::TableColumnType) {
      expect = Expect::Type;
      if (site == Site::TableColumnType && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("FOR ORDINALITY", "FOR ORDINALITY", "position in the JSON row path", CompletionKind::Keyword, 140);
    } else if (site == Site::TableColumn) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        keywordChoices = std::move(nameSite.keywords);
        if (prefix.empty())
          add("JSON_TABLE column", "column_name integer PATH '$.field'", "JSON_TABLE column declaration",
              CompletionKind::Snippet, 139, 0);
      }
    } else if (site == Site::TablePath) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        keywordChoices = std::move(nameSite.keywords);
        if (prefix.empty()) add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 140, 2);
      }
    } else if (site == Site::Path) {
      expect = Expect::Expression;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 140, 2);
    } else if (site == Site::Fallback) {
      if (!parameterPrefix) {
        expect = Expect::FixedKeywords;
        functions();
        if (qualifier.empty() && !quotedPrefix) keywordChoices = {"NULL", "TRUE", "FALSE"};
      }
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      keywordChoices = std::move(nameSite.keywords);
    }
    return true;
  }
  bool sqlServerMethodGrammar() {
    const auto owner = nameSite.sqlServerStaticMethod ? nameSite.sqlServerStaticMethod : sqlServerInstanceMethod;
    if (!nameSite.sqlServerXmlWriteMethod &&
        (!owner || (nameSite.sqlServerXmlRowMethod && *owner != SqlServerMethodOwner::Xml))) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const bool existingCall = openingParenthesisFollows();
    if (nameSite.sqlServerXmlWriteMethod) {
      if (owner == SqlServerMethodOwner::Xml) {
        const auto member = spelling("modify", quotedPrefix);
        const auto insertion = existingCall ? member : member + "('')";
        add("modify", insertion, "xml · update nodes with an XML DML string", CompletionKind::Function, 156,
            existingCall ? insertion.size() : member.size() + 2);
      }
      return true;
    }
    if (nameSite.sqlServerXmlRowMethod) {
      const auto member = spelling("nodes", quotedPrefix);
      const auto insertion = existingCall ? member : member + "('')";
      add("nodes", insertion, "xml · row source, requires table and column aliases", CompletionKind::Function, 156,
          existingCall ? insertion.size() : member.size() + 2);
      return true;
    }
    for (const auto &method : sqlServerTypeMethods) {
      if (method.owner != *owner || method.staticMethod != bool(nameSite.sqlServerStaticMethod)) continue;
      const std::string label(method.name);
      const auto member = spelling(label, quotedPrefix);
      const auto insertion = existingCall ? member : member + "()";
      add(label, insertion, std::string(sqlServerMethodOwnerName(*owner)) + " · " +
          std::string(sqlServerMethodResultName(method.result)), CompletionKind::Function, 156,
          existingCall || !method.arity ? insertion.size() : member.size() + 1);
    }
    return true;
  }
  bool sqlServerFullTextGrammar() {
    using Site = SqlServerFullTextCompletion;
    const auto site = nameSite.sqlServerFullText;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::RankLimit || site == Site::RankOrLanguage) {
      if (!qualifier.empty() || quotedPrefix) return true;
      if (site == Site::RankOrLanguage && !parameterPrefix)
        add("LANGUAGE", "LANGUAGE ", "full-text language name or LCID", CompletionKind::Keyword, 150);
      variables();
    } else if (site == Site::LanguageKeyword) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("LANGUAGE", "LANGUAGE ", "full-text language name or LCID", CompletionKind::Keyword, 150);
    } else if (site == Site::Search || site == Site::LanguageValue) {
      if (!qualifier.empty() || quotedPrefix) return true;
      variables();
      if (!parameterPrefix && prefix.empty()) {
        const bool search = site == Site::Search;
        add("N''", "N''", search ? "Unicode full-text search" : "language name",
            CompletionKind::Keyword, 139, 2);
      }
    } else if (!parameterPrefix) {
      if (nameSite.sqlServerFullTextTable.empty()) {
        columns();
      } else if (catalog && qualifier.empty()) {
        const auto target = sqlServerRelationCatalogName(nameSite.sqlServerFullTextTable, names);
        if (const auto table = target.empty() ? std::optional<TableDefinition>{} : catalog->findTable(names, target)) {
          std::size_t inspected = 0;
          for (const auto &column : table->columns) {
            stop();
            if (++inspected > options.maxCatalogEntries) {
              result.truncated = true;
              break;
            }
            if (possibleSqlServerFullTextColumn(column.type, column.sqlType.get()))
              add(column.name, spelling(column.name, quotedPrefix), table->name + " · full-text source",
                  CompletionKind::Column, 147);
          }
        }
      }
      if (site == Site::Target && !quotedPrefix) {
        add("*", "*", "all full-text indexed columns", CompletionKind::Keyword, 119);
        if (qualifier.empty()) {
          const bool opened = openingParenthesisFollows();
          add("PROPERTY", opened ? "PROPERTY" : "PROPERTY(", "search a document property",
              CompletionKind::Keyword, 128);
        }
      }
    }
    return true;
  }
  bool tiDbAdvisorGrammar() {
    using Site = TiDbAdvisorCompletion;
    const auto site = nameSite.tiDbAdvisor;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Keywords) {
      keywordChoices = std::move(nameSite.keywords);
      return true;
    }
    if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      if (site == Site::Option) {
        const auto end = skipHorizontal(result.replacement.end);
        const bool hasEquals = end < source.size() && source[end] == '=';
        for (const auto option : {TiDbAdvisorOptionKind::MaxIndexCount, TiDbAdvisorOptionKind::MaxIndexColumns,
                                  TiDbAdvisorOptionKind::MaxQueryCount, TiDbAdvisorOptionKind::Timeout}) {
          const std::string name(tiDbAdvisorOptionName(option));
          add(name, hasEquals ? name : name + " = ", "TiDB index advisor option", CompletionKind::Keyword, 150);
        }
      }
      if (site == Site::QueryText)
        add("SQL", "''", "query to analyze", CompletionKind::Snippet, 150, 1);
      if (site == Site::Timeout)
        add("30s", "'30s'", "duration", CompletionKind::Snippet, 150);
      if (site == Site::Integer)
        add("1", "1", "positive integer", CompletionKind::Snippet, 150);
    }
    return true;
  }
  bool tiDbExplainGrammar() {
    if (dialect != Dialect::TiDB) return false;
    const auto site = nameSite.tiDbExplain;
    if (site == TiDbExplainCompletion::Format) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      for (const auto mode : {TiDbExplainFormat::Row, TiDbExplainFormat::Brief, TiDbExplainFormat::Traditional,
                              TiDbExplainFormat::Verbose, TiDbExplainFormat::CostTrace, TiDbExplainFormat::Dot,
                              TiDbExplainFormat::Hint, TiDbExplainFormat::Binary, TiDbExplainFormat::TiDbJson}) {
        const std::string name(tiDbExplainFormatName(mode));
        add(fold(name), "'" + std::string(name) + "'", "TiDB plan output format", CompletionKind::Keyword, 150);
      }
      return true;
    }
    if (site != TiDbExplainCompletion::None) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      keywordChoices = std::move(nameSite.keywords);
      return true;
    }
    if (before.size() == 1 &&
        (wordAt(before, 0, "EXPLAIN") || wordAt(before, 0, "DESC") || wordAt(before, 0, "DESCRIBE"))) {
      for (const auto *word : {"ANALYZE", "FORMAT", "FOR CONNECTION", "SELECT", "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"})
        add(word, std::string(word) + " ", "TiDB query plan", CompletionKind::Keyword, 140);
    }
    return false;
  }
  bool tiDbSnapshotGrammar() {
    using Site = TiDbSnapshotCompletion;
    const auto site = nameSite.tiDbSnapshot;
    if (site == Site::None) return false;
    if (site == Site::Value) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!qualifier.empty() || quotedPrefix) return true;
      if (parameterPrefix) {
        variables();
        return true;
      }
      add("NOW", "NOW()", "TiDB snapshot timestamp", CompletionKind::Function, 155, 4);
      add("CURRENT_TIMESTAMP", "CURRENT_TIMESTAMP", "TiDB snapshot timestamp", CompletionKind::Function, 154);
      add("TIDB_BOUNDED_STALENESS", "TIDB_BOUNDED_STALENESS(, )",
          "select an available timestamp inside a range", CompletionKind::Function, 153, 23);
      variables();
      return true;
    }
    if (qualifier.empty() && !parameterPrefix && !quotedPrefix)
      for (const auto &phrase : nameSite.tiDbSnapshotKeywords)
        add(phrase, phrase + " ", "TiDB historical snapshot", CompletionKind::Keyword, 151);
    if (site == Site::RequiredKeyword) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return true;
    }
    return false;
  }
  bool oracleFlashbackGrammar() {
    using Site = OracleFlashbackCompletion;
    const auto site = nameSite.oracleFlashback;
    if (site == Site::None) return false;
    if (site == Site::OptionalClause) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        for (const auto &word : nameSite.keywords)
          add(word, word, "Oracle flashback clause", CompletionKind::Keyword, 120);
      nameSite.keywords.clear();
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Clause) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return true;
    }
    variables();
    const bool scn = site == Site::Scn || site == Site::LowerScn || site == Site::UpperScn;
    if (scn && !quotedPrefix && !parameterPrefix &&
        ((qualifier.size() == 1 && fold(qualifier[0]) == "DBMS_FLASHBACK") ||
         (qualifier.size() == 2 && fold(qualifier[0]) == "SYS" && fold(qualifier[1]) == "DBMS_FLASHBACK"))) {
      add("GET_SYSTEM_CHANGE_NUMBER", "GET_SYSTEM_CHANGE_NUMBER", "current system change number",
          CompletionKind::Function, 150);
    }
    if (parameterPrefix) {
      std::set<std::string> names;
      for (const auto &token : tokens) {
        stop();
        if (token.kind != TokenKind::Parameter || token.value.empty() || token.value.front() != ':' ||
            token.range.begin == result.replacement.begin || !names.insert(fold(token.value)).second) continue;
        add(token.value, token.value, "Oracle snapshot bind parameter", CompletionKind::Variable, 135);
      }
      return true;
    }
    if (!qualifier.empty() || quotedPrefix) return true;
    if (site == Site::LowerScn || site == Site::LowerTime) keywordChoices.emplace_back("MINVALUE");
    if (site == Site::UpperScn || site == Site::UpperTime) keywordChoices.emplace_back("MAXVALUE");
    if (scn) {
      add("DBMS_FLASHBACK.GET_SYSTEM_CHANGE_NUMBER", "DBMS_FLASHBACK.GET_SYSTEM_CHANGE_NUMBER",
          "current system change number", CompletionKind::Function, 131);
    } else {
      keywordChoices.insert(keywordChoices.end(), {"SYSTIMESTAMP", "CURRENT_TIMESTAMP", "SYSDATE"});
      add("TIMESTAMP literal", "TIMESTAMP ''", "historical timestamp", CompletionKind::Snippet, 130, 11);
    }
    functions();
    return true;
  }
  bool oraclePaginationGrammar() {
    if (!nameSite.oraclePagination) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!qualifier.empty() || quotedPrefix) return true;
    if (!parameterPrefix) keywordChoices = std::move(nameSite.keywords);
    if (!nameSite.oraclePaginationValue) return true;
    if (!parameterPrefix) variables();
    if (parameterPrefix) {
      std::set<std::string> binds;
      for (const auto &token : tokens) {
        stop();
        if (token.kind != TokenKind::Parameter || token.value.empty() || token.value.front() != ':' ||
            token.range.begin == result.replacement.begin || !binds.insert(fold(token.value)).second)
          continue;
        add(token.value, token.value, "Oracle bind parameter", CompletionKind::Variable, 135);
      }
    } else {
      const bool opening = openingParenthesisFollows();
      for (const auto *name : {"ABS", "CEIL", "FLOOR", "ROUND", "TRUNC", "TO_NUMBER", "COALESCE", "NVL"}) {
        const auto text = opening ? std::string(name) : std::string(name) + "()";
        add(name, text, "numeric or convertible row-limit expression", CompletionKind::Function, 127,
            opening ? text.size() : text.size() - 1);
      }
    }
    return true;
  }
  bool mySqlJsonMembershipGrammar() {
    using Site = MySqlMemberCompletion;
    const auto site = nameSite.mySqlMember;
    if (site == Site::None) return false;
    if (site == Site::Lead) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("MEMBER OF", "MEMBER OF ()", "test JSON membership", CompletionKind::Keyword, 135, 11);
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Tail) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        const bool opening = openingParenthesisFollows();
        add("OF", opening ? "OF " : "OF ()", "test JSON membership", CompletionKind::Keyword, 145, opening ? 3 : 4);
      }
    } else if (!parameterPrefix) {
      columns();
      variables();
      if (qualifier.empty() && !quotedPrefix) {
        const bool opening = openingParenthesisFollows();
        const auto document = [&](std::string name) {
          const auto text = opening ? name : name + "()";
          add(name, text, "JSON document", CompletionKind::Function, 142, opening ? text.size() : text.size() - 1);
        };
        if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None) {
          for (const auto &fn : mySqlJsonFunctions)
            if (fn.result == MySqlJsonResult::Document && fn.available(dialect, options.language))
              document(std::string(fn.name));
        } else {
          for (const auto *name : {"JSON_ARRAY", "JSON_OBJECT", "JSON_EXTRACT"}) document(name);
        }
      }
    }
    return true;
  }
  bool mySqlFullTextGrammar() {
    using Site = MySqlFullTextCompletion;
    const auto site = nameSite.mySqlFullText;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Column) {
      if (!parameterPrefix) columns();
    } else if (site == Site::Term) {
      variables();
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("''", "''", "full-text search term", CompletionKind::Keyword, 145, 1);
      if (!parameterPrefix) functions();
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      if (site == Site::Against && !openingParenthesisFollows())
        add("AGAINST", "AGAINST ()", "full-text search term", CompletionKind::Keyword, 150, 9);
      else
        keywordChoices = std::move(nameSite.keywords);
    }
    return true;
  }
  bool mySqlJsonValueGrammar() {
    using Site = MySqlJsonValueCompletion;
    const auto site = nameSite.mySqlJsonValue;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix || quotedPrefix || !qualifier.empty()) return true;
    switch (site) {
    case Site::Path:
      add("'$'", "'$'", "JSON document root", CompletionKind::Keyword, 150);
      add("'$.'", "'$.'", "JSON object member path", CompletionKind::Keyword, 145, 3);
      break;
    case Site::Clauses:
      if (nameSite.jsonValueMayReturn) keywordChoices.push_back("RETURNING");
      if (nameSite.jsonValueMayEmpty) {
        keywordChoices.push_back("NULL ON EMPTY");
        keywordChoices.push_back("ERROR ON EMPTY");
      }
      if (nameSite.jsonValueMayError) {
        keywordChoices.push_back("NULL ON ERROR");
        keywordChoices.push_back("ERROR ON ERROR");
        add("DEFAULT", "DEFAULT ", "provide a literal fallback", CompletionKind::Keyword, 145);
      }
      break;
    case Site::Type:
      for (const auto type : mySqlJsonValueTypes)
        if (type != "YEAR" || options.language.mySqlAtLeast(8, 0, 22))
          add(std::string(type), std::string(type), "JSON_VALUE return type", CompletionKind::Type, 150);
      break;
    case Site::Charset: keywordChoices = {"utf8mb4", "utf8mb3", "ascii", "binary"}; break;
    case Site::DefaultValue:
      add("''", "''", "string fallback", CompletionKind::Keyword, 150, 1);
      keywordChoices = {"0", "TRUE", "FALSE"};
      break;
    case Site::Events:
      if (nameSite.jsonValueMayEmpty) keywordChoices.push_back("EMPTY");
      if (nameSite.jsonValueMayError) keywordChoices.push_back("ERROR");
      break;
    case Site::None: break;
    }
    return true;
  }
  bool mySqlFileOutputGrammar() {
    if (dialect != Dialect::MySQL || before.size() < 2 || !qualifier.empty() ||
        quotedPrefix || parameterPrefix) return false;
    const auto last = before.size() - 1;
    if (wordAt(before, last - 1, "INTO") && (wordAt(before, last, "DUMPFILE") || wordAt(before, last, "OUTFILE"))) {
      if (options.snippets) add("''", "''", "server output file path", CompletionKind::Snippet, 150, 1);
    } else if (last >= 2 && before[last].kind == TokenKind::String &&
               wordAt(before, last - 1, "OUTFILE") && wordAt(before, last - 2, "INTO")) {
      keywordChoices = {"CHARACTER SET", "FIELDS", "LINES"};
    } else {
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    return true;
  }
  bool mySqlLoadGrammar() {
    if (dialect != Dialect::MySQL || !wordAt(before, 0, "LOAD") || !qualifier.empty() ||
        quotedPrefix || parameterPrefix) return false;
    if (before.size() > 1 && !wordAt(before, 1, "DATA")) return false;
    const auto last = before.size() - 1;
    std::vector<std::string> choices;
    if (last == 0) choices = {"DATA"};
    else if (last == 1) choices = {"LOW_PRIORITY", "CONCURRENT", "LOCAL", "INFILE"};
    else if (wordAt(before, last, "LOW_PRIORITY") || wordAt(before, last, "CONCURRENT"))
      choices = {"LOCAL", "INFILE"};
    else if (wordAt(before, last, "LOCAL")) choices = {"INFILE"};
    else if (wordAt(before, last, "INFILE")) {
      if (options.snippets) add("''", "''", "input file path", CompletionKind::Snippet, 150, 1);
    } else if (before[last].kind == TokenKind::String && wordAt(before, last - 1, "INFILE"))
      choices = {"REPLACE", "IGNORE", "INTO TABLE"};
    else if (wordAt(before, last, "INTO")) choices = {"TABLE"};
    else if (wordAt(before, last, "FIELDS") || wordAt(before, last, "COLUMNS"))
      choices = {"TERMINATED BY", "OPTIONALLY ENCLOSED BY", "ENCLOSED BY", "ESCAPED BY"};
    else if (wordAt(before, last, "LINES")) choices = {"STARTING BY", "TERMINATED BY"};
    else return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    keywordChoices = std::move(choices);
    return true;
  }
  bool postgresNotificationGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        before.empty() || !qualifier.empty() || parameterPrefix) return false;
    const bool unlisten = wordAt(before, 0, "UNLISTEN");
    const bool notify = wordAt(before, 0, "NOTIFY");
    if (!unlisten && !notify && !wordAt(before, 0, "LISTEN")) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (before.size() == 1) {
      if (declarations)
        for (const auto &name : declarations->postgresNotificationChannels(options.maxCatalogEntries))
          add(name, spelling(name, quotedPrefix), "notification channel referenced in this script",
              CompletionKind::Keyword, 155);
      if (unlisten && !quotedPrefix) keywordChoices = {"*"};
    } else if (notify && before.size() == 3 && ident(before[1]) && isSymbol(before[2], ",") &&
               !quotedPrefix && options.snippets) {
      add("''", "''", "notification payload", CompletionKind::Snippet, 150, 1);
    }
    return true;
  }
  bool sqlServerSetGrammar() {
    if (dialect != Dialect::SQLServer || !wordAt(before, 0, "SET") ||
        !qualifier.empty() || quotedPrefix) return false;
    if (parameterPrefix && before.size() == 1) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return true;
    }
    if (parameterPrefix) return false;
    const bool statistics = wordAt(before, 1, "STATISTICS");
    const std::size_t first = statistics ? 2 : 1;
    if (before.size() > first &&
        (before[first].kind != TokenKind::Word ||
         !sqlServerSetSpelling(before[first].value, statistics))) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (before.size() == first || isSymbol(before.back(), ",")) {
      for (const auto &option : sqlServerSetSpellings) {
        if (option.statistics != statistics) continue;
        add(std::string(option.name), std::string(option.name) + " ", "SQL Server session option",
            CompletionKind::Keyword, 145);
      }
      if (before.size() == 1) {
        keywordChoices = {"TRANSACTION ISOLATION LEVEL"};
        add("STATISTICS", "STATISTICS ", "SQL Server statistics output", CompletionKind::Keyword, 145);
      }
    } else if (sqlServerSetSpelling(before.back().value, statistics)) {
      keywordChoices = {"ON", "OFF"};
    }
    return true;
  }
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
  bool postgresRoleGrammar() {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        parameterPrefix || !qualifier.empty() || before.empty()) return false;
    const bool alter = wordAt(before, 0, "ALTER");
    if (!alter && !wordAt(before, 0, "CREATE") && !wordAt(before, 0, "DROP")) return false;
    if (before.size() == 1 && !quotedPrefix) {
      for (const std::string form : {"ROLE", "USER", "GROUP"})
        add(form, form + " ", "PostgreSQL role", CompletionKind::Keyword, 145);
      if (alter && options.language.postgresAtLeast(9))
        add("SYSTEM", "SYSTEM ", "persisted PostgreSQL configuration", CompletionKind::Keyword, 145);
      return false;
    }
    if (nameSite.postgresSystemParameter) {
      const bool set = wordAt(before, before.size() - 1, "SET");
      postgresParameters(set, true);
      if (!set && !quotedPrefix) keywordChoices = {"ALL"};
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return true;
    }
    if (nameSite.postgresRoleName) objects(CatalogObjectKind::Role);
    else if (nameSite.postgresRoleDatabase) objects(CatalogObjectKind::Database);
    else if (nameSite.postgresRoleParameter && !quotedPrefix) {
      const bool set = wordAt(before, before.size() - 1, "SET");
      postgresParameters(set);
      if (!set) keywordChoices = {"ALL"};
    } else if (alter && nameSite.postgresSearchPathSchema &&
               (wordAt(before, 1, "ROLE") || wordAt(before, 1, "USER") || wordAt(before, 1, "DATABASE"))) {
      objects(CatalogObjectKind::Schema);
      if (!quotedPrefix) {
        keywordChoices = {"DEFAULT"};
        if (options.language.postgresAtLeast(19)) keywordChoices.emplace_back("NULL");
      }
    } else return false;
    if (!quotedPrefix && !nameSite.keywords.empty() && !nameSite.postgresRoleParameter)
      keywordChoices = std::move(nameSite.keywords);
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    return true;
  }
  void oracleDatabaseLinkChoices() {
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const auto &connection = nameSite.oracleLinkConnectionPrefix;
    if (!quotedPrefix && qualifier.empty() && connection.empty()) keywordChoices = std::move(nameSite.keywords);
    if (!catalog || nameSite.kind != NameCompletionKind::OracleDatabaseLink) return;

    std::string domain = connection;
    if (qualifier.size() > 64 || 2 * qualifier.size() > before.size()) return;
    for (const auto &part : qualifier) {
      if (part.size() > 128) return;
      domain += asciiUpper(part) + ".";
    }
    // In the middle of a dotted link, complete only the current component.
    // A following @ is a connection qualifier, not a second object reference.
    auto next = nextCompletionToken();
    std::string tail;
    while (next != tokens.end() && (isSymbol(*next, ".") || isSymbol(*next, "@"))) {
      tail += next->value;
      advanceCompletionToken(next);
      if (next == tokens.end() || !ident(*next) || next->value.size() > 128) return;
      tail += asciiUpper(next->value);
      if (tail.size() > 128) return;
      advanceCompletionToken(next);
    }
    const auto links = catalog->listObjects(names, CatalogObjectKind::DatabaseLink, options.maxCatalogEntries + 1);
    result.truncated |= links.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(links.size(), options.maxCatalogEntries); ++i) {
      stop();
      const auto &link = links[i];
      const bool publicLink = link.schema == "PUBLIC";
      if (nameSite.oraclePublicDatabaseLink && publicLink != *nameSite.oraclePublicDatabaseLink) continue;
      // CURRENT_SCHEMA changes relation lookup, not ownership of private database links.
      if (!publicLink && link.schema != oracleSessionOwner) continue;
      if (link.name.empty() || link.name.size() > 128) continue;
      const auto full = asciiUpper(link.name);
      if (full.size() <= domain.size() + tail.size() || full.compare(0, domain.size(), domain) != 0 ||
          full.compare(full.size() - tail.size(), tail.size(), tail) != 0) continue;
      auto label = full.substr(domain.size(), full.size() - domain.size() - tail.size());
      auto replacement = result.replacement;
      auto insert = spelling(full, true);
      if (!connection.empty() || !tail.empty()) {
        if (label.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$#") != std::string::npos) continue;
        insert = spelling(label, quotedPrefix);
      } else if (!qualifier.empty()) {
        const auto start = before[before.size() - 2 * qualifier.size()].range.begin;
        const auto fragment = std::string_view(source).substr(start, replacement.begin - start);
        // Never widen a replacement across a user's comment.
        if (fragment.find("/*") != std::string_view::npos || fragment.find("--") != std::string_view::npos) {
          if (label.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$#") != std::string::npos) continue;
          insert = spelling(label, quotedPrefix);
        } else replacement.begin = start;
      }
      add(label, insert, link.detail.empty() ? (publicLink ? "Public database link" : "Private database link") : link.detail,
          CompletionKind::Keyword, 148, std::string::npos, 0, replacement);
    }
  }

  bool db2OrderGrammar() {
    if (dialect != Dialect::Db2) return false;
    const auto slot = nameSite.db2OrderSite;
    if (slot == Db2OrderSite::Key) {
      // Keep the ordinary sort expressions in the same candidate list.
      if (!db2OrderDesignators.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        const auto next = nextCompletionToken();
        if (next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "OF")
          grammarKeyword("ORDER", "Db2 ORDER OF", 145);
        else
          grammarKeyword("ORDER OF", "Db2 inherited sort keys", 145);
      }
      return false;
    }
    if (slot != Db2OrderSite::Designator && slot != Db2OrderSite::Of) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!qualifier.empty() || parameterPrefix) return true;
    if (slot == Db2OrderSite::Of) {
      if (!quotedPrefix) keywordChoices = {"OF"};
    } else {
      for (const auto &name : db2OrderDesignators) {
        stop();
        add(name, spelling(name, quotedPrefix), "Db2 ordered source in this SELECT", CompletionKind::Alias, 158);
      }
    }
    return true;
  }
  void dorisTypeSuggestions(std::size_t depth) {
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix || !qualifier.empty() || quotedPrefix) return;
    for (const auto &entry : detail::dorisSignatureTypes) {
      if (std::string_view(entry.name) == "TIMESTAMPTZ" && detail::dorisBefore4(options.language)) continue;
      add(entry.name, entry.name, "Doris 数据类型", CompletionKind::Type, 140);
    }
    if (before.size() >= 2 && isSymbol(before.back(), "<") && wordAt(before, before.size() - 2, "MAP"))
      return;
    if (depth >= std::min<std::size_t>(detail::dorisCollectionLimit, options.language.limits.nesting)) return;
    const auto next = nextCompletionToken();
    const bool existing = next != tokens.end() && (isSymbol(*next, "<") || isSymbol(*next, "<>"));
    for (const std::string keyword : {"ARRAY", "MAP", "STRUCT"}) {
      if (existing) add(keyword, keyword, "Doris 集合类型", CompletionKind::Type, 145);
      else add(keyword, keyword + "<>", "Doris 集合类型", CompletionKind::Type, 145, keyword.size() + 1);
    }
  }
  bool dorisShowFunctionGrammar() {
    if (!wordAt(before, 0, "SHOW") || !wordAt(before, 1, "CREATE")) return false;
    const bool scoped = wordAt(before, 2, "GLOBAL") || wordAt(before, 2, "SESSION") ||
                        wordAt(before, 2, "LOCAL");
    const std::size_t function = scoped ? 3 : 2;
    if (!scoped && !wordAt(before, function, "FUNCTION")) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const bool plain = qualifier.empty() && !quotedPrefix;
    if (before.size() == function) {
      if (plain) keywordChoices = {"FUNCTION"};
      return true;
    }
    if (!wordAt(before, function, "FUNCTION")) return true;
    std::size_t i = function + 1;
    if (i == before.size() || (i + 2 == before.size() && ident(before[i]) && isSymbol(before[i + 1], "."))) {
      objectKind = CatalogObjectKind::Function;
      expect = Expect::CatalogObject;
      return true;
    }
    if (!ident(before[i++])) return true;
    if (i < before.size() && isSymbol(before[i], ".")) {
      if (++i == before.size() || !ident(before[i++])) return true;
    }
    if (i == before.size()) {
      const auto next = nextCompletionToken();
      if (plain && (next == tokens.end() || !isSymbol(*next, "(")))
        add("()", "()", "函数参数类型列表", CompletionKind::Keyword, 145, 1);
      return true;
    }
    if (!isSymbol(before[i++], "(")) return true;
    // Fallback when the probe could not reach an incomplete signature.
    // Commas inside DECIMAL(p,s) or STRUCT<x:INT,y:INT> are not parameters.
    std::size_t depth = 1, angles = 0;
    for (; i < before.size() && depth; ++i) {
      stop();
      if (isSymbol(before[i], "(")) ++depth;
      else if (isSymbol(before[i], ")")) --depth;
      else if (isSymbol(before[i], "<")) ++angles;
      else if (angles && isSymbol(before[i], ">")) --angles;
    }
    if (depth) {
      if (depth == 1 && !angles && plain && (isSymbol(before.back(), "(") || isSymbol(before.back(), ",")))
        dorisTypeSuggestions(0);
      return true;
    }
    if (i == before.size()) {
      if (plain) keywordChoices = {"FROM", "IN"};
      return true;
    }
    if (!wordAt(before, i, "FROM") && !wordAt(before, i, "IN")) return true;
    if (++i == before.size()) return olapNamespaceCandidates(false, false);
    if (i + 2 == before.size() && ident(before[i]) && isSymbol(before.back(), "."))
      return olapNamespaceCandidates(false, true);
    return true;
  }
  void dorisIndexCandidates() {
    if (!catalog || !qualifier.empty()) return;
    // The owning table follows the cursor. Stop at a missing component or
    // a statement boundary instead of mixing same-named indexes from all DBs.
    auto next = nextCompletionToken();
    std::vector<std::string> table;
    if (next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "ON") {
      do {
        advanceCompletionToken(next);
        if (next == tokens.end() || !ident(*next) || table.size() == 3) return;
        table.push_back(next->value);
        advanceCompletionToken(next);
      } while (next != tokens.end() && isSymbol(*next, "."));
    }
    const auto offer = [&](const std::string &name, std::string owner) {
      stop();
      const auto upper = fold(name);
      if (!catalog->current()) owner += " · 缓存";
      add(name, spelling(name, quotedPrefix || upper == "PRIMARY" || upper == "ON" || upper == "IF"),
          std::move(owner), CompletionKind::Index, 152);
    };
    const auto cap = options.maxCatalogEntries;
    if (!table.empty()) {
      const auto indexes = catalog->listTableIndexes(names, table, cap + 1);
      result.truncated |= indexes.size() > cap;
      for (std::size_t i = 0; i < std::min(cap, indexes.size()); ++i) offer(indexes[i], table.back());
      return;
    }
    const auto indexes = catalog->listObjects(names, CatalogObjectKind::Index, cap + 1);
    result.truncated |= indexes.size() > cap;
    for (std::size_t i = 0; i < std::min(cap, indexes.size()); ++i) {
      stop();
      const auto &index = indexes[i];
      if (!index.database.empty() && !names.database.empty() && key(index.database) != key(names.database)) continue;
      if (!index.schema.empty() && !names.schema.empty() && key(index.schema) != key(names.schema)) continue;
      offer(index.name, index.parent);
    }
  }

  bool dorisPolicyGrammar() {
    const bool drop = wordAt(before, 0, "DROP");
    if ((!drop && !wordAt(before, 0, "CREATE")) || !qualifier.empty()) return false;
    if (before.size() == 1) {
      if (!quotedPrefix && detail::dorisPolicyAvailable(options.language, InspectionKind::DorisAnalyzers))
        add("INVERTED INDEX", "INVERTED INDEX ", "倒排索引组件", CompletionKind::Keyword, 140);
      return false; // Keep ordinary object kinds too.
    }
    if (!wordAt(before, 1, "INVERTED")) return false;
    const auto fixed = [&](std::vector<std::string> words) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix) keywordChoices = std::move(words);
      return true;
    };
    if (!detail::dorisPolicyAvailable(options.language, InspectionKind::DorisAnalyzers)) return fixed({});
    if (before.size() == 2) return fixed({"INDEX"});
    if (!wordAt(before, 2, "INDEX")) return fixed({});
    if (before.size() == 3) {
      std::vector<std::string> choices;
      for (const auto &policy : detail::dorisIndexPolicies)
        if (detail::dorisPolicyAvailable(options.language, policy.listing)) choices.emplace_back(policy.keyword);
      return fixed(std::move(choices));
    }
    for (const auto &policy : detail::dorisIndexPolicies) {
      if (!wordAt(before, 3, policy.keyword) || !detail::dorisPolicyAvailable(options.language, policy.listing))
        continue;
      std::size_t pos = 4;
      const bool guarded = wordAt(before, pos, "IF");
      if (guarded) {
        ++pos;
        if (!drop) {
          if (pos == before.size()) return fixed({"NOT EXISTS"});
          if (!wordAt(before, pos++, "NOT")) return fixed({});
        }
        if (pos == before.size()) return fixed({"EXISTS"});
        if (!wordAt(before, pos++, "EXISTS")) return fixed({});
      }
      if (pos == before.size()) {
        if (drop) dorisPolicyCandidates(policy.listing, false);
        if (!guarded) return fixed({drop ? "IF EXISTS" : "IF NOT EXISTS"});
        return fixed({});
      }
      if (!ident(before[pos]) || drop) return fixed({});
      if (++pos == before.size()) {
        const auto next = nextCompletionToken();
        if (next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "PROPERTIES")
          return fixed({});
        return fixed({"PROPERTIES"});
      }
      // The parser captures each property key/value slot independently.
      if (!wordAt(before, pos, "PROPERTIES")) return fixed({});
      return false;
    }
    return fixed({});
  }

  bool dorisIndexMaintenanceGrammar() {
    const bool cancel = wordAt(before, 0, "CANCEL");
    const bool drop = wordAt(before, 0, "DROP") && wordAt(before, 1, "INDEX");
    if (!drop && !cancel && !wordAt(before, 0, "BUILD")) return false;
    const auto words = [&](std::vector<std::string> choices) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix) keywordChoices = std::move(choices);
      return true;
    };
    std::size_t i = 1;
    if (cancel) {
      if (before.size() == 1) return words({"BUILD INDEX ON"});
      if (!wordAt(before, i++, "BUILD")) return false;
    }
    if (i == before.size()) return words({cancel ? "INDEX ON" : "INDEX"});
    if (!wordAt(before, i++, "INDEX")) return words({});
    const bool guarded = drop && wordAt(before, i, "IF");
    if (guarded) {
      if (++i == before.size()) return words({"EXISTS"});
      if (!wordAt(before, i++, "EXISTS")) return words({});
    }
    if (!cancel) {
      if (i == before.size()) {
        dorisIndexCandidates();
        const auto next = nextCompletionToken();
        const bool existingOn = next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "ON";
        if (!drop && !existingOn) return words({"ON"});
        if (drop && !guarded && !existingOn) return words({"IF EXISTS"});
        return words({});
      }
      if (drop || !wordAt(before, i, "ON")) {
        if (!ident(before[i++])) return words({});
      }
    }
    if (i == before.size()) return words({"ON"});
    if (!wordAt(before, i++, "ON")) return words({});
    for (std::size_t component = 0; component < 3; ++component) {
      if (i == before.size()) {
        if (qualifier.size() != component) return words({});
        objectKind = CatalogObjectKind::Table;
        expect = Expect::CatalogObject;
        return true;
      }
      if (!ident(before[i++])) return words({});
      if (i == before.size() || !isSymbol(before[i], ".")) break;
      ++i;
      if (component == 2) return words({});
    }
    if (cancel || drop) return words({});
    if (i == before.size()) return words({"PARTITION", "TEMPORARY PARTITION"});
    if (i + 1 == before.size() && wordAt(before, i, "TEMPORARY")) return words({"PARTITION"});
    // Partition identifiers and live job ids are not column names.
    return words({});
  }

  bool olapRefreshGrammar(bool star) {
    const auto keywords = [&](std::vector<std::string> choices) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix) keywordChoices = std::move(choices);
      return true;
    };
    if (before.size() == 1)
      return star ? keywords({"EXTERNAL TABLE", "MATERIALIZED VIEW"})
                  : keywords({"TABLE", "DATABASE", "CATALOG"});
    if (star && !wordAt(before, 1, "EXTERNAL")) return false; // Materialized view grammar.
    if (star && before.size() == 2) return keywords({"TABLE"});
    const std::size_t kind = star ? 2 : 1;
    const bool table = wordAt(before, kind, "TABLE");
    const bool database = !star && wordAt(before, kind, "DATABASE");
    if (!table && !database && (star || !wordAt(before, kind, "CATALOG"))) return keywords({});
    const std::size_t limit = table ? 3 : database ? 2 : 1;
    std::size_t i = kind + 1;
    for (std::size_t part = 0; ; ++part) {
      if (part == limit) return keywords({});
      if (i == before.size()) {
        if (qualifier.size() != part) return keywords({});
        if (!table) return olapNamespaceCandidates(!database, part != 0);
        objectKind = CatalogObjectKind::Table;
        expect = Expect::CatalogObject;
        return true;
      }
      if (!ident(before[i++])) return keywords({});
      if (i == before.size() || !isSymbol(before[i], ".")) break;
      ++i;
    }
    if (i == before.size()) {
      if (star) return keywords({"PARTITION"});
      if (!table) return keywords({"PROPERTIES"});
    }
    if (!table && before.size() == i + 2 && wordAt(before, i, "PROPERTIES") &&
        isSymbol(before.back(), "(") && qualifier.empty() && !quotedPrefix) {
      for (const std::string value : {"true", "false"}) {
        const auto option = "'invalid_cache' = '" + value + "'";
        add(option, option, "刷新缓存策略", CompletionKind::Keyword, 145);
      }
    }
    return keywords({});
  }
  bool olapNamespaceGrammar() {
    if (!names.olapCatalogs || parameterPrefix || routineHeader || before.empty()) return false;
    const bool star = options.language.extension == SqlExtension::StarRocks;
    if (isDorisGrammar(options.language.extension) &&
        (dorisPolicyGrammar() || dorisIndexMaintenanceGrammar())) return true;
    if (!star && dorisShowFunctionGrammar()) return true;
    if (wordAt(before, 0, "REFRESH")) return olapRefreshGrammar(star);
    const bool use = wordAt(before, 0, "USE");
    if (star && wordAt(before, 0, "SET") && before.size() == 1 &&
        qualifier.empty() && !quotedPrefix) {
      add("CATALOG", "CATALOG ", "切换当前目录", CompletionKind::Keyword, 145);
      return false; // Keep ordinary SET session options available.
    }
    const bool switchTo = star ? before.size() == 2 && wordAt(before, 0, "SET") && wordAt(before, 1, "CATALOG")
                               : before.size() == 1 && wordAt(before, 0, "SWITCH");
    const bool qualified = use && before.size() == 3 && qualifier.size() == 1 && isSymbol(before.back(), ".");
    if (!qualified && (!qualifier.empty() || (!switchTo && !(use && before.size() == 1)))) return false;

    return olapNamespaceCandidates(switchTo, qualified);
  }
  bool olapNamespaceCandidates(bool catalogOnly, bool qualified, bool allowCatalog = true) {
    if (parameterPrefix || (catalogOnly && qualified) || qualifier.size() > 1 ||
        (qualified && qualifier.empty())) return false;
    const bool star = options.language.extension == SqlExtension::StarRocks;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!catalogOnly) {
      auto target = names;
      if (qualified) {
        target.database = qualifier.front();
        target.separateMySqlSchema = true;
        if (!names.separateMySqlSchema || target.database != names.database) target.schema.clear();
      }
      const bool separate = target.separateMySqlSchema;
      const auto &current = separate ? target.schema : target.database;
      const auto kind = separate ? CatalogObjectKind::Schema : CatalogObjectKind::Database;
      const auto offer = [&](const auto &name) {
        if (!name.empty())
          add(name, spelling(name, quotedPrefix), "数据库", CompletionKind::Database, 153);
      };
      offer(current);
      for (const auto &name : namespaceNames(target, kind, current)) offer(name);
    }
    if (!qualified && allowCatalog) {
      const auto offer = [&](const std::string &name) {
        if (name.empty()) return;
        add(name, spelling(name, quotedPrefix) + (catalogOnly ? "" : qualifierSuffix()),
            catalogOnly ? "目录" : "选择目录中的数据库", CompletionKind::Database, 137);
      };
      offer(star ? "default_catalog" : "internal");
      auto catalogs = names;
      if (catalogs.separateMySqlSchema) offer(catalogs.database);
      else {
        // A legacy (db, db) snapshot establishes a database, not a catalog.
        // Ask for explicit catalog owners only until a catalog is selected.
        catalogs.separateMySqlSchema = true;
        catalogs.database.clear();
        catalogs.schema.clear();
      }
      for (const auto &name : namespaceNames(catalogs, CatalogObjectKind::Database, catalogs.database))
        offer(name);
    }
    return true;
  }
  void grammar() {
    if (nameSite.typeName && isDorisGrammar(options.language.extension)) {
      dorisTypeSuggestions(nameSite.dorisCollectionDepth);
      return;
    }
    if (olapNamespaceGrammar()) return;
    if (options.language.extension == SqlExtension::StarRocks && nameSite.typeName) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (quotedPrefix || parameterPrefix || !qualifier.empty()) return;
      const bool mapKey = before.size() >= 2 && wordAt(before, before.size() - 2, "MAP") &&
          before.back().value == "<";
      for (const auto *word : {"BOOLEAN", "TINYINT", "SMALLINT", "INT", "BIGINT", "LARGEINT", "DECIMAL",
                               "FLOAT", "DOUBLE", "DATE", "DATETIME", "CHAR", "VARCHAR", "STRING"})
        add(word, word, "StarRocks data type", CompletionKind::Type, 140);
      if (!mapKey) {
        for (const auto *word : {"JSON", "BITMAP", "HLL", "PERCENTILE", "VARBINARY"})
          add(word, word, "StarRocks data type", CompletionKind::Type, 138);
        const auto next = nextCompletionToken();
        const bool existing = next != tokens.end() && next->kind == TokenKind::Symbol &&
                              (next->value == "<" || next->value == "<>");
        for (const std::string word : {"ARRAY", "MAP", "STRUCT"}) {
          if (existing) add(word, word, "StarRocks collection type", CompletionKind::Type, 145);
          else add(word, word + "<>", "StarRocks collection type", CompletionKind::Type, 145, word.size() + 1);
        }
      }
      return;
    }
    if (dorisIndexPropertyGrammar() || olapOutputKey() || db2OrderGrammar()) return;
    if (!routineSite.damengParameterModes.empty() && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const auto next = nextCompletionToken();
      // Do not duplicate a mode already to the right of the caret, or
      // consume the following type, destination variable or a comment.
      if (next == tokens.end() || next->kind != TokenKind::Word ||
          (asciiUpper(next->value) != "IN" && asciiUpper(next->value) != "OUT")) {
        const auto end = result.replacement.end;
        const bool space = end >= source.size() || !std::isspace(static_cast<unsigned char>(source[end]));
        for (const auto &mode : routineSite.damengParameterModes)
          add(mode, mode + (space ? " " : ""), "DMSQL parameter mode", CompletionKind::Keyword, 145);
      }
    }
    if (options.language.extension == SqlExtension::Dameng &&
        nameSite.kind == NameCompletionKind::OracleDatabaseLink) {
      // DM links are single identifiers. Do not apply Oracle's domain
      // splitting, owner checks or case folding to a quoted DM link.
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!catalog || !qualifier.empty()) return;
      const auto links = catalog->listObjects(names, CatalogObjectKind::DatabaseLink, options.maxCatalogEntries + 1);
      result.truncated |= links.size() > options.maxCatalogEntries;
      for (std::size_t i = 0; i < std::min(links.size(), options.maxCatalogEntries); ++i) {
        stop();
        const auto &link = links[i];
        if (!link.name.empty())
          add(link.name, spelling(link.name, quotedPrefix), link.detail, CompletionKind::Keyword, 148);
      }
      return;
    }
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
        (nameSite.oracleDatabaseLinkDdl || nameSite.kind == NameCompletionKind::OracleDatabaseLink)) {
      oracleDatabaseLinkChoices();
      return;
    }
    if (clickHouseSettingsGrammar()) return;
    if (isInterSystemsSql(dialect) && !before.empty() && wordAt(before, before.size() - 1, "SELECT") &&
        !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || !wordAt(tokens, std::size_t(next - tokens.begin()), "%NOLOCK"))
        add("%NOLOCK", "%NOLOCK", "InterSystems SELECT modifier", CompletionKind::Keyword, 100);
    }
    if (compositeFieldSite) {
      expect = Expect::FixedKeywords;
      return;
    }
    // A dot after a T-SQL variable starts a member lookup. Only a table
    // alias can qualify its columns; unrelated FROM columns are not members.
    if (before.size() >= 2 && isSymbol(before.back(), ".") && sqlServerVariableAt(before.size() - 2)) {
      if (!sqlServerMethodGrammar()) expect = Expect::FixedKeywords;
      return;
    }
    if (!nameSite.oracleViewConstraintTarget.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!catalog || parameterPrefix || !qualifier.empty()) return;
      const auto view = catalog->findTable(names, nameSite.oracleViewConstraintTarget);
      if (!view || !view->oracleConstraints) return;
      ColumnBudget budget(*this);
      for (const auto &item : *view->oracleConstraints) {
        if (!budget.visit()) break;
        if (!item.name || !budget.accept(*item.name)) continue;
        add(*item.name, spelling(*item.name, quotedPrefix), "Oracle view constraint", CompletionKind::Alias, 150);
      }
      return;
    }
    if (nameSite.oracleViewAliases) {
      listColumns = std::move(*nameSite.oracleViewAliases);
      for (const auto &name : nameSite.oracleViewKeyColumns) assignedColumns.insert(key(name));
      columnListDetail = "Oracle view column";
      expect = Expect::ColumnList;
      punctuationCompletion = true;
      return;
    }
    if (nameSite.columnVisibility && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      if (dialect != Dialect::MariaDB)
        add("VISIBLE", "VISIBLE", "include the column in wildcard projections", CompletionKind::Keyword, 150);
      add("INVISIBLE", "INVISIBLE", "require an explicit reference to the column", CompletionKind::Keyword, 150);
    }
    if (nameSite.trimDirection || nameSite.trimFrom || nameSite.trimOperand) {
      if (qualifier.empty() && !parameterPrefix && !quotedPrefix) {
        if (nameSite.trimDirection)
          for (const auto *direction : {"BOTH", "LEADING", "TRAILING"})
            add(direction, std::string(direction) + " ", "TRIM direction", CompletionKind::Keyword, 146);
        if (nameSite.trimFrom)
          add("FROM", "FROM ", "TRIM source expression", CompletionKind::Keyword, 145);
      }
      expect = nameSite.trimFrom && !nameSite.trimDirection ? Expect::FixedKeywords : Expect::Expression;
      return;
    }
    if (nameSite.postgresPublicationFilter && !parameterPrefix) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() ||
          (qualifier.size() == 1 && key(qualifier.front()) == key(nameSite.columnAlias))) {
        columnListTarget = std::move(nameSite.columnTable);
        targetColumns();
      }
      if (!quotedPrefix && (qualifier.empty() ||
          (qualifier.size() == 1 && key(qualifier.front()) == "pg_catalog"))) {
        if (qualifier.empty()) keywordChoices = {"TRUE", "FALSE", "NULL", "NOT", "CASE", "CAST"};
        const bool needsParentheses = !openingParenthesisFollows();
        for (const auto &builtin : builtinOperators({dialect, options.language.extension})) {
          stop();
          if (builtin.kind != RoutineKind::Scalar || builtin.volatility != FunctionVolatility::Immutable) continue;
          if (builtin.name == "DATE_BIN" && !options.language.postgresAtLeast(14)) continue;
          const auto name = canonicalIdentifier(dialect, builtin.name, false);
          add(name, needsParentheses ? name + "()" : name, "immutable PostgreSQL built-in",
              CompletionKind::Function, 120, name.size() + std::size_t(needsParentheses));
        }
      }
      return;
    }
    if (nameSite.postgresSubscribedPublications && !parameterPrefix && qualifier.empty()) {
      if (catalog) {
        const auto subscriptions = catalog->listObjects(names, CatalogObjectKind::Subscription, options.maxCatalogEntries + 1);
        result.truncated |= subscriptions.size() > options.maxCatalogEntries;
        for (const auto &subscription : subscriptions) {
          stop();
          if (subscription.name != *nameSite.postgresSubscribedPublications || !subscription.postgresSubscriptionState ||
              !subscription.postgresSubscriptionState->publications) continue;
          const auto &publications = *subscription.postgresSubscriptionState->publications;
          result.truncated |= publications.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(publications.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &name = publications[i];
            add(name, spelling(name, quotedPrefix), "publication in this subscription", CompletionKind::Keyword, 148);
          }
          break;
        }
      }
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (nameSite.mySqlTablespace && !parameterPrefix && qualifier.empty()) {
      expect = Expect::CatalogObject;
      objectKind = CatalogObjectKind::Tablespace;
      return;
    }
    if (nameSite.sqlServerPartitionObject && !parameterPrefix && qualifier.empty()) {
      if (catalog) {
        const auto kind = *nameSite.sqlServerPartitionObject;
        const bool function = kind == CatalogObjectKind::PartitionFunction;
        const auto entries = catalog->listObjects(names, kind, options.maxCatalogEntries + 1);
        result.truncated |= entries.size() > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(entries.size(), options.maxCatalogEntries); ++i) {
          stop();
          const auto &name = entries[i].name;
          add(name, spelling(name, quotedPrefix), function ? "partition function" : "partition scheme",
              function ? CompletionKind::Function : CompletionKind::TableGroup, 145);
        }
      }
      expect = Expect::FixedKeywords;
      return;
    }
    if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
        before.size() == 1 && qualifier.empty() && !quotedPrefix &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
      add("PARTITION FUNCTION", "PARTITION FUNCTION ", "SQL Server partition function", CompletionKind::Keyword, 140);
      add("PARTITION SCHEME", "PARTITION SCHEME ", "SQL Server partition scheme", CompletionKind::Keyword, 140);
    }
    if (nameSite.postgresReplicationObject && !parameterPrefix) {
      objects(*nameSite.postgresReplicationObject);
      if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(10) && before.size() == 1 && qualifier.empty() && !quotedPrefix &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
      add("PUBLICATION", "PUBLICATION ", "PostgreSQL replication publication", CompletionKind::Keyword, 145);
      add("SUBSCRIPTION", "SUBSCRIPTION ", "PostgreSQL replication subscription", CompletionKind::Keyword, 145);
    }
    if (nameSite.kind == NameCompletionKind::OceanBaseTableGroup) {
      objects(CatalogObjectKind::TableGroup);
      expect = Expect::FixedKeywords;
      return;
    }
    if (nameSite.postgresReindexTarget && !parameterPrefix) {
      using Target = PgReindexTarget;
      switch (*nameSite.postgresReindexTarget) {
      case Target::Index: objects(CatalogObjectKind::Index); break;
      case Target::Table:
        objects(CatalogObjectKind::Table);
        objects(CatalogObjectKind::MaterializedView);
        break;
      case Target::Schema: objects(CatalogObjectKind::Schema); break;
      case Target::Database:
      case Target::System:
        if (!names.database.empty() && qualifier.empty())
          add(names.database, spelling(names.database, quotedPrefix), "current PostgreSQL database", CompletionKind::Database, 145);
        break;
      }
      if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (postgresRoleGrammar()) return;
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None && qualifier.empty() && !parameterPrefix) {
      if (nameSite.mySqlReplication && !nameSite.expression) {
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (nameSite.mySqlAccountManagement) {
        if (nameSite.kind == NameCompletionKind::MySqlAccount && catalog) {
          const auto accounts = catalog->listObjects(names, CatalogObjectKind::MySqlAccount, options.maxCatalogEntries + 1);
          result.truncated |= accounts.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(accounts.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &account = accounts[i];
            add(account.name + "@" + account.schema,
                spelling(account.name, true) + "@" + spelling(account.schema, true),
                "MySQL account", CompletionKind::Keyword, 148);
          }
        }
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (before.size() == 1 && !quotedPrefix && (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") ||
          wordAt(before, 0, "DROP") || wordAt(before, 0, "RENAME"))) {
        add("USER", "USER ", "MySQL account", CompletionKind::Keyword, 145);
        if (options.language.mySqlAtLeast(8, 0, 11) && (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP")))
          add("ROLE", "ROLE ", "MySQL role", CompletionKind::Keyword, 145);
      }
      if (before.size() == 1 && !quotedPrefix && wordAt(before, 0, "SET"))
        add("PASSWORD", "PASSWORD ", "MySQL account password change", CompletionKind::Keyword, 145);
      if (before.size() == 1 && !quotedPrefix) {
        const bool modern = options.language.mySqlAtLeast(8, 0, 22);
        const bool legacy = !options.language.mySqlVersion || !options.language.mySqlAtLeast(8, 4);
        if (wordAt(before, 0, "START") || wordAt(before, 0, "STOP") || wordAt(before, 0, "RESET")) {
          if (modern) add("REPLICA", "REPLICA ", "MySQL replication channel", CompletionKind::Keyword, 145);
          if (legacy) add("SLAVE", "SLAVE ", "legacy MySQL replication channel", CompletionKind::Keyword, 130);
        }
        if (wordAt(before, 0, "RESET") && options.language.mySqlAtLeast(8, 2))
          add("BINARY LOGS AND GTIDS", "BINARY LOGS AND GTIDS", "reset MySQL binary logs and GTID history", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "CHANGE") && options.language.mySqlAtLeast(8, 0, 23))
          add("REPLICATION SOURCE TO", "REPLICATION SOURCE TO ", "configure a MySQL replica channel", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "CHANGE") && legacy)
          add("MASTER TO", "MASTER TO ", "legacy MySQL replication source", CompletionKind::Keyword, 130);
        if (wordAt(before, 0, "PURGE"))
          add("BINARY LOGS", "BINARY LOGS ", "purge MySQL binary logs up to a cutoff", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "FLUSH"))
          add("PRIVILEGES", "PRIVILEGES", "reload the MySQL privilege tables", CompletionKind::Keyword, 145);
      }
    }
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
        !quotedPrefix && qualifier.empty() && before.size() == 1 &&
        (wordAt(before, 0, "INSERT") || wordAt(before, 0, "REPLACE"))) {
      const auto ignored = options.language.mySqlAtLeast(5, 7);
      add("DELAYED", "DELAYED ", ignored ? "deprecated; ignored by current MySQL" : "legacy queued insert",
          CompletionKind::Keyword, 95);
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension)) {
      if (nameSite.kind == NameCompletionKind::PostgresEventTriggerFunction) {
        functions(Invocation::EventTriggerFunction);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (nameSite.postgresEventTrigger || nameSite.kind == NameCompletionKind::PostgresEventTrigger) {
        if (nameSite.kind == NameCompletionKind::PostgresEventTrigger && qualifier.empty() && catalog) {
          const auto entries = catalog->listObjects(names, CatalogObjectKind::EventTrigger, options.maxCatalogEntries + 1);
          result.truncated |= entries.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(entries.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &entry = entries[i];
            add(entry.name, spelling(entry.name, quotedPrefix), entry.detail, CompletionKind::Trigger, 148);
          }
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      const bool wrapper = nameSite.kind == NameCompletionKind::PostgresForeignWrapper;
      const bool server = nameSite.kind == NameCompletionKind::PostgresForeignServer;
      if (wrapper || server || nameSite.postgresForeignData) {
        if ((wrapper || server) && qualifier.empty() && catalog) {
          const auto kind = wrapper ? CatalogObjectKind::ForeignDataWrapper : CatalogObjectKind::ForeignServer;
          const auto entries = catalog->listObjects(names, kind, options.maxCatalogEntries + 1);
          result.truncated |= entries.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(entries.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &entry = entries[i];
            add(entry.name, spelling(entry.name, quotedPrefix), entry.detail, CompletionKind::Keyword, 148);
          }
        } else if (nameSite.kind == NameCompletionKind::Schema) {
          objects(CatalogObjectKind::Schema);
        } else if (nameSite.kind == NameCompletionKind::FunctionObject) {
          functions();
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty()) {
        const auto offer = [&](const char *entry) {
          add(entry, std::string(entry) + " ", "PostgreSQL foreign data", CompletionKind::Keyword, 145);
        };
        const bool administration = wordAt(before, 0, "CREATE") ||
            wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP");
        if (administration && before.size() == 1) {
          for (const auto *entry : {"FOREIGN DATA WRAPPER", "SERVER", "USER MAPPING", "FOREIGN TABLE"}) offer(entry);
          add("EVENT TRIGGER", "EVENT TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if ((administration && before.size() == 2 && wordAt(before, 1, "EVENT")) ||
                   (before.size() == 3 && wordAt(before, 0, "COMMENT") && wordAt(before, 1, "ON") && wordAt(before, 2, "EVENT"))) {
          add("TRIGGER", "TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if (before.size() == 2 && wordAt(before, 0, "COMMENT") && wordAt(before, 1, "ON")) {
          add("EVENT TRIGGER", "EVENT TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if (administration && before.size() == 2 && wordAt(before, 1, "FOREIGN")) {
          offer("DATA WRAPPER");
          offer("TABLE");
        } else if (administration && before.size() == 3 && wordAt(before, 1, "FOREIGN") && wordAt(before, 2, "DATA")) {
          offer("WRAPPER");
        } else if (administration && before.size() == 2 && wordAt(before, 1, "USER")) {
          offer("MAPPING");
        } else if (wordAt(before, 0, "IMPORT")) {
          if (before.size() == 1) offer("FOREIGN SCHEMA");
          else if (before.size() == 2 && wordAt(before, 1, "FOREIGN")) offer("SCHEMA");
        }
      }
    }
    if (nameSite.postgresPeriodAvailable && !quotedPrefix)
      add("PERIOD", "PERIOD ", "PostgreSQL temporal foreign-key column", CompletionKind::Keyword, 150);
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None) {
      if (!quotedPrefix && qualifier.empty() &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
        std::size_t linkType = 1;
        if (!wordAt(before, 0, "DROP") && wordAt(before, linkType, "SHARED")) ++linkType;
        if (wordAt(before, linkType, "PUBLIC")) ++linkType;
        if (before.size() == linkType) {
          const auto offer = [&](const char *entry) {
            add(entry, std::string(entry) + " ", "Oracle database link", CompletionKind::Keyword, 146);
          };
          offer("DATABASE LINK");
          if (before.size() == 1 || wordAt(before, before.size() - 1, "SHARED")) offer("PUBLIC DATABASE LINK");
          if (before.size() == 1 && !wordAt(before, 0, "DROP")) offer("SHARED DATABASE LINK");
        } else if (before.size() == linkType + 1 && wordAt(before, linkType, "DATABASE")) {
          add("LINK", "LINK ", "Oracle database link", CompletionKind::Keyword, 146);
        }
      }
      // IF EXISTS is optional before a reference. It must not consume the
      // object slot. After IF, the parser still requires EXISTS alone.
      if (nameSite.keywords.size() == 1 && nameSite.keywords.front() == "IF EXISTS" &&
          (nameSite.kind == NameCompletionKind::Table || nameSite.kind == NameCompletionKind::View ||
           nameSite.kind == NameCompletionKind::FunctionObject || nameSite.kind == NameCompletionKind::ProcedureObject ||
           nameSite.kind == NameCompletionKind::Sequence)) {
        if (!quotedPrefix && qualifier.empty() && !parameterPrefix)
          grammarKeyword(nameSite.keywords.front(), "Oracle existence guard", 150);
        nameSite.keywords.clear();
      }
      if (nameSite.kind == NameCompletionKind::OracleIndexName) {
        objects(CatalogObjectKind::Index);
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty() && wordAt(before, 0, "CREATE")) {
        if (before.size() == 1)
          add("BITMAP INDEX", "BITMAP INDEX ", "Oracle bitmap index", CompletionKind::Keyword, 145);
        else if (before.size() == 2 && wordAt(before, 1, "BITMAP"))
          add("INDEX", "INDEX ", "Oracle bitmap index", CompletionKind::Keyword, 145);
      }
      if (nameSite.kind == NameCompletionKind::OracleSynonym || nameSite.kind == NameCompletionKind::OracleSynonymTarget) {
        if (nameSite.kind == NameCompletionKind::OracleSynonym) {
          objects(CatalogObjectKind::Synonym);
        } else {
          for (const auto kind : {CatalogObjectKind::Table, CatalogObjectKind::View, CatalogObjectKind::MaterializedView,
                                  CatalogObjectKind::Sequence, CatalogObjectKind::Function, CatalogObjectKind::Procedure,
                                  CatalogObjectKind::Package, CatalogObjectKind::Type, CatalogObjectKind::Synonym})
            objects(kind);
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty() &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP") || wordAt(before, 0, "ALTER")) &&
          (before.size() == 1 || (before.size() == 2 && wordAt(before, 1, "PUBLIC")) ||
           (before.size() == 3 && wordAt(before, 1, "OR") && wordAt(before, 2, "REPLACE")))) {
        add("SYNONYM", "SYNONYM ", "Oracle synonym", CompletionKind::Keyword, 145);
        if (!wordAt(before, before.size() - 1, "PUBLIC"))
          add("PUBLIC SYNONYM", "PUBLIC SYNONYM ", "Oracle public synonym", CompletionKind::Keyword, 145);
      }
      if (!quotedPrefix && qualifier.empty() && before.size() == 1 &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP") || wordAt(before, 0, "ALTER")))
        add("TABLESPACE", "TABLESPACE ", "Oracle tablespace", CompletionKind::Keyword, 145);
    }
    if (mysql(dialect) && qualifier.empty() && !quotedPrefix && wordAt(before, 0, "SET")) {
      if (prefix.rfind("@", 0) == 0 && before.size() == 1) {
        expect = Expect::ScalarVariable;
        punctuationCompletion = true;
        return;
      }
      const bool afterScope = before.size() == 2 &&
          (wordAt(before, 1, "SESSION") || wordAt(before, 1, "GLOBAL") || wordAt(before, 1, "LOCAL") ||
           wordAt(before, 1, "PERSIST") || wordAt(before, 1, "PERSIST_ONLY"));
      if (!parameterPrefix && (before.size() == 1 || afterScope)) {
        for (const std::string name : {"sql_mode", "autocommit", "time_zone", "transaction_isolation", "optimizer_switch"})
          add(name, name + " = ", "MySQL system variable", CompletionKind::Variable, 145);
        if (!afterScope) {
          for (const std::string scope : {"SESSION", "GLOBAL", "LOCAL"})
            add(scope, scope + " ", "MySQL setting scope", CompletionKind::Keyword, 145);
          if (dialect == Dialect::MySQL && options.language.mySqlAtLeast(8, 0, 11))
            for (const std::string scope : {"PERSIST", "PERSIST_ONLY"})
              add(scope, scope + " ", "MySQL persistent setting scope", CompletionKind::Keyword, 145);
        }
      }
    }
    if (nameSite.mySqlExplainDatabase) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      objects(CatalogObjectKind::Database);
      return;
    }
    if (nameSite.h2TypedTableName) {
      expect = Expect::FixedKeywords;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("Typed column", "column_name INTEGER = ARRAY[]", "H2 table column declaration",
            CompletionKind::Snippet, 142, 0);
      return;
    }
    if (nameSite.h2TypedTableValue) {
      rowSourceArgument = true;
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        add("ARRAY", "ARRAY[]", "values for this H2 table column", CompletionKind::Keyword, 150, 6);
        add("ROW", "ROW()", "values for this H2 table column", CompletionKind::Keyword, 145, 4);
        keywordChoices = {"NULL"};
      }
      functions();
      variables();
      return;
    }
    if (dialect == Dialect::H2 && before.size() == 1 && wordAt(before, 0, "CALL") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const bool opened = openingParenthesisFollows();
      for (const std::string name : {"TABLE", "TABLE_DISTINCT"})
        add(name, name + (opened ? "" : "()"), "H2 typed table",
            CompletionKind::Function, 135, name.size() + (opened ? 0 : 1));
    }
    if (nameSite.mySqlJsonArrowPath) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 155, 2);
      return;
    }
    if (dialect == Dialect::Oracle && before.size() == 1 && wordAt(before, 0, "SET") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("TRANSACTION", "TRANSACTION ", "configure the current transaction", CompletionKind::Keyword, 148);
      if (options.language.extension == SqlExtension::Dameng) {
        add("IDENTITY_INSERT", "IDENTITY_INSERT ", "configure explicit identity values", CompletionKind::Keyword, 149);
        expect = Expect::FixedKeywords;
        return;
      }
    }
    if (dialect == Dialect::Oracle && before.size() == 1 && wordAt(before, 0, "ALTER") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("SESSION SET", "SESSION SET ", "configure the current session", CompletionKind::Keyword, 148);
      if (options.language.extension == SqlExtension::None)
        for (const std::string kind : {"FUNCTION", "PROCEDURE", "PACKAGE"})
          add(kind, kind + " ", "alter a PL/SQL object", CompletionKind::Keyword, 148);
    }
    if (dialect == Dialect::Db2 && wordAt(before, 0, "SET") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix && (before.size() == 1 ||
          (before.size() == 2 && wordAt(before, 1, "CURRENT")))) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      keywordChoices = before.size() == 1 ? std::vector<std::string>{"SCHEMA", "CURRENT SCHEMA", "ISOLATION",
          "CURRENT ISOLATION", "PATH", "CURRENT PATH", "CURRENT_PATH", "LOCK TIMEOUT", "CURRENT LOCK TIMEOUT"}
          : std::vector<std::string>{"SCHEMA", "SQLID", "ISOLATION", "PATH", "LOCK TIMEOUT"};
      return;
    }
    if (dialect == Dialect::Db2 && wordAt(before, 0, "SET") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix &&
        ((before.size() == 2 && wordAt(before, 1, "LOCK")) ||
         (before.size() == 3 && wordAt(before, 1, "CURRENT") && wordAt(before, 2, "LOCK")))) {
      expect = Expect::FixedKeywords;
      keywordChoices = {"TIMEOUT"};
      return;
    }
    if (nameSite.db2PathValue) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (catalog) objects(CatalogObjectKind::Schema);
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        qualifier.empty() && !parameterPrefix && !before.empty() &&
        (wordAt(before, 0, "SET") || wordAt(before, 0, "RESET") || wordAt(before, 0, "SHOW"))) {
      if (nameSite.postgresSearchPathSchema) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        objects(CatalogObjectKind::Schema);
        if (!quotedPrefix && (isSymbol(before.back(), "=") || wordAt(before, before.size() - 1, "TO"))) {
          keywordChoices = {"DEFAULT"};
          if (options.language.postgresAtLeast(19)) keywordChoices.emplace_back("NULL");
        }
        return;
      }
      const bool set = wordAt(before, 0, "SET");
      const bool show = wordAt(before, 0, "SHOW");
      if (before.size() == 1 || (set && before.size() == 2 &&
          (wordAt(before, 1, "LOCAL") || wordAt(before, 1, "SESSION")))) {
        postgresParameters(set);
        if (set) {
          for (const std::string clause : {"SCHEMA", "ROLE", "NAMES", "SESSION AUTHORIZATION"})
            add(clause, clause + " ", "PostgreSQL session setting", CompletionKind::Keyword, 142);
          if (before.size() == 1)
            for (const std::string scope : {"LOCAL", "SESSION"})
              add(scope, scope + " ", "PostgreSQL parameter scope", CompletionKind::Keyword, 142);
        } else {
          add("ALL", "ALL", "all PostgreSQL run-time parameters", CompletionKind::Keyword, 142);
          if (show)
            for (const std::string parameter : {"server_encoding", "server_version"})
              add(parameter, parameter, "PostgreSQL server information", CompletionKind::Keyword, 142);
        }
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
    }
    if (nameSite.db2SchemaValue) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (catalog) objects(CatalogObjectKind::Schema);
        if (!quotedPrefix) keywordChoices = {"USER", "SESSION_USER", "CURRENT_USER", "SYSTEM_USER"};
      }
      return;
    }
    if (nameSite.oracleSessionSchema || nameSite.oracleSessionKeywords) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (nameSite.oracleSessionSchema) objects(CatalogObjectKind::Schema);
        else if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (nameSite.oracleDomainIndexType) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!parameterPrefix && (qualifier.empty() || (qualifier.size() == 1 && asciiUpper(qualifier.front()) == "CTXSYS"))) {
        for (const std::string type : {"CONTEXT", "CTXCAT", "CTXRULE"}) {
          const auto candidate = qualifier.empty() ? "CTXSYS." + type : type;
          add(candidate, candidate, "Oracle Text index type", CompletionKind::Type, 145);
        }
      }
      return;
    }
    if (nameSite.privilegeCatalogObject) {
      expect = Expect::CatalogObject;
      objectKind = *nameSite.privilegeCatalogObject;
      return;
    }
    if (nameSite.oracleTransactionOptions || nameSite.oracleTransactionName ||
        nameSite.cockroachTransactionOptions) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        if (nameSite.oracleTransactionName && prefix.empty())
          add("''", "''", "transaction name", CompletionKind::Keyword, 145, 1);
        else keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (nameSite.windowModifiers) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return;
    }
    if (nameSite.mySqlJsonArgument != MySqlJsonArgument::Value && prefix.empty() && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix) {
      using Role = MySqlJsonArgument;
      const auto role = nameSite.mySqlJsonArgument;
      if (role == Role::Mode) {
        add("'one'", "'one'", "one matching path", CompletionKind::Keyword, 152);
        add("'all'", "'all'", "all matching paths", CompletionKind::Keyword, 151);
      } else if (role == Role::Key) {
        if (options.snippets) add("'key'", "'key'", "JSON member name", CompletionKind::Snippet, 150, 1, 3);
      } else if (role != Role::Document) {
        if (role == Role::Path || role == Role::SinglePath)
          add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 152, 2);
        if (options.snippets) {
          if (role != Role::InsertPath)
            add("'$.field'", "'$.field'", "JSON object member path", CompletionKind::Snippet, 151, 3, 5);
          add("'$[0]'", "'$[0]'", "JSON array element path", CompletionKind::Snippet, 150, 3, 1);
        }
      }
    }
    if (nameSite.sqlServerJsonPath && prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 152, 2);
      if (options.snippets) {
        add("'$.field'", "'$.field'", "JSON object member path", CompletionKind::Snippet, 151, 3, 5);
        add("'$[0]'", "'$[0]'", "JSON array element path", CompletionKind::Snippet, 150, 3, 1);
      }
    }
    if (nameSite.sqlServerJsonSearchMode && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("0", "0", "JSON_CONTAINS · equality", CompletionKind::Keyword, 152);
      add("1", "1", "JSON_CONTAINS · LIKE", CompletionKind::Keyword, 151);
    }
    if (nameSite.sqlServerJsonReturnType) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        for (const auto *type : sqlServerJsonValueTypes)
          add(type, type, "JSON_VALUE RETURNING", CompletionKind::Type, 145);
      return;
    }
    if (nameSite.sqlServerJsonKeywords) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return;
    }
    if (nameSite.sqliteJsonRoot && prefix.empty())
      add("'$'", "'$'", "SQLite JSON root path", CompletionKind::Keyword, 110);
    if (nameSite.duckDbLambdaArgument && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const bool reduce = *nameSite.duckDbLambdaArgument == DuckDbLambdaFunction::Reduce;
      const std::string parameters = reduce ? "lambda acc, x: " : "lambda x: ";
      add("LAMBDA", parameters, "DuckDB list callback", CompletionKind::Snippet, 180, 7, reduce ? 3 : 1);
    }
    if (nameSite.cockroachShardColumns) {
      expect = Expect::ColumnList;
      listColumns = std::move(*nameSite.cockroachShardColumns);
      columnListDetail = "next column of the hash-sharded index key";
      return;
    }
    if (nameSite.sqlServerLocalIndexColumns) {
      expect = Expect::ColumnList;
      listColumns = std::move(*nameSite.sqlServerLocalIndexColumns);
      columnListDetail = "column declared in this table type or variable";
      return;
    }
    if (nameSite.oracleIteratorRecord && !qualifier.empty() && !parameterPrefix) {
      expect = Expect::FixedKeywords;
      const auto &columns = nameSite.oracleIteratorRecord->columns;
      const auto count = std::min(columns.size(), options.maxCatalogEntries);
      result.truncated |= count < columns.size();
      for (std::size_t i = 0; i < count; ++i) {
        stop();
        const auto &column = columns[i];
        add(column.name, spelling(column.name, quotedPrefix), "PL/SQL iterator record field", CompletionKind::Column, 185);
      }
      return;
    }
    if (nameSite.oracleIteratorCursors && !parameterPrefix) {
      std::size_t offered = 0;
      for (const auto &cursor : *nameSite.oracleIteratorCursors) {
        stop();
        if ((cursor.weak && !nameSite.oracleIteratorAllowsWeakCursor) ||
            (cursor.cursor && !nameSite.oracleIteratorAllowsNamedCursor) ||
            cursor.name.size() != qualifier.size() + 1 ||
            !std::equal(qualifier.begin(), qualifier.end(), cursor.name.begin())) continue;
        if (offered++ >= options.maxCatalogEntries) { result.truncated = true; break; }
        const auto &name = cursor.name.back();
        add(name, spelling(name, quotedPrefix), cursor.variable ? "PL/SQL REF CURSOR" : "PL/SQL cursor",
            CompletionKind::Cursor, 184);
      }
    }
    if (qualifier.empty() && !parameterPrefix)
      for (const auto &name : nameSite.oracleIteratorCursorParameters) {
        stop();
        auto insertion = spelling(name, quotedPrefix);
        if (!nameSite.oracleIteratorCursorAssociationPresent) insertion += " => ";
        add(name, insertion, "PL/SQL cursor parameter", CompletionKind::RoutineParameter, 186);
      }
    if (!nameSite.oracleIteratorLocals.empty() && qualifier.empty() && !parameterPrefix) {
      punctuationCompletion = true;
      for (const auto &name : nameSite.oracleIteratorLocals)
        add(name, spelling(name, quotedPrefix), "PL/SQL iterator variable", CompletionKind::Variable, 185);
    }
    if (!nameSite.lambdaLocals.empty()) {
      punctuationCompletion = true;
      if (nameSite.duckDbColumnLambdaBody) {
        expect = Expect::FixedKeywords;
        if (qualifier.empty() && !quotedPrefix && !parameterPrefix) functions();
      }
      if (qualifier.empty() && !parameterPrefix)
        for (const auto &name : nameSite.lambdaLocals)
          add(name, spelling(name, quotedPrefix), options.language.extension == SqlExtension::ClickHouse
              ? "ClickHouse lambda parameter" : "DuckDB lambda parameter", CompletionKind::Variable, 185);
      return;
    }
    if (nameSite.mySqlSelectIntoTarget) {
      expect = Expect::VariableTarget;
      if (!before.empty() && wordAt(before, before.size() - 1, "INTO") && !quotedPrefix && !parameterPrefix)
        keywordChoices = {"OUTFILE", "DUMPFILE"};
      return;
    }
    if (mySqlLoadGrammar() || mySqlFileOutputGrammar() || postgresNotificationGrammar() || sqlServerSetGrammar() || tiDbAdvisorGrammar() || tiDbExplainGrammar() || tiDbSnapshotGrammar() || oracleFlashbackGrammar() || oraclePaginationGrammar() || mySqlJsonValueGrammar() ||
        mySqlJsonMembershipGrammar() || mySqlFullTextGrammar() || postgresJsonPredicateGrammar() ||
        postgresJsonGrammar() || sqlServerMethodGrammar() || sqlServerFullTextGrammar()) return;
    if (dialect == Dialect::SQLServer && before.size() == 1 &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "UPDATE") || wordAt(before, 0, "DROP")) &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("STATISTICS", "STATISTICS", "SQL Server optimizer statistics", CompletionKind::Keyword, 150);
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(10) && before.size() == 1 &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP")) &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("STATISTICS", "STATISTICS", "PostgreSQL extended statistics", CompletionKind::Keyword, 145);
    if (nameSite.collationName) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (parameterPrefix) return;
      const auto offer = [&](std::initializer_list<const char *> names) {
        for (const auto *name : names)
          add(name, dialect == Dialect::PostgreSQL ? quote(name) :
                    dialect == Dialect::SQLServer ? name : spelling(name, quotedPrefix),
              "collation", CompletionKind::Keyword, 145);
      };
      if (dialect == Dialect::PostgreSQL) {
        if (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == "pg_catalog"))
          offer({"C", "POSIX", "default"});
      } else if (qualifier.empty()) {
        if (dialect == Dialect::SQLite) offer({"BINARY", "NOCASE", "RTRIM"});
        else if (mysql(dialect)) offer({"utf8mb4_bin", "utf8mb4_general_ci", "utf8mb4_unicode_ci"});
        else if (dialect == Dialect::SQLServer && !quotedPrefix) offer({"database_default"});
      }
      return;
    }
    if (!nameSite.postgresIndexChoices.empty() && !parameterPrefix && !quotedPrefix && qualifier.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      for (const auto &choice : nameSite.postgresIndexChoices)
        add(choice, choice, options.language.extension == SqlExtension::CockroachDb ? "CockroachDB index" :
            choice == "hnsw" || choice == "ivfflat" ? "pgvector index method" :
            "PostgreSQL index", CompletionKind::Keyword, 148);
      return;
    }
    if (nameSite.collationSuffix && !parameterPrefix && !quotedPrefix && qualifier.empty())
      add("COLLATE", "COLLATE ", "select a comparison or sorting collation", CompletionKind::Keyword, 108);
    if (!nameSite.oracleBulkAttributeMembers.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix) keywordChoices = std::move(nameSite.oracleBulkAttributeMembers);
      return;
    }
    if (nameSite.oracleCursorForAttribute) {
      const auto &owner = *nameSite.oracleCursorForAttribute;
      bool visible = owner == "SQL";
      for (auto scope = visibleRoutineScope(); scope && !visible; scope = routine.ast.scopes[scope].parent) {
        bool shadowed = false;
        for (auto id : routine.ast.scopes[scope].symbols) {
          stop();
          const auto &symbol = routine.ast.symbols[id];
          if (symbol.name == owner && routineSymbolVisible(symbol, cursor)) {
            visible = oracleRefcursor(symbol);
            shadowed = true;
            break;
          }
        }
        if (shadowed) break;
        for (auto id : routine.ast.scopes[scope].cursors) {
          stop();
          const auto &cursor = routine.ast.cursors[id];
          if (cursor.name == owner && cursor.origin.end <= result.replacement.begin) {
            visible = true;
            break;
          }
        }
      }
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (visible)
        for (auto name : oracleCursorAttributes) keywordChoices.emplace_back(name);
      if (owner == "SQL" && options.language.extension == SqlExtension::None) {
        add("BULK_ROWCOUNT", "BULK_ROWCOUNT()", "rows affected by one FORALL iteration",
            CompletionKind::Keyword, 155, std::string_view("BULK_ROWCOUNT(").size());
        add("BULK_EXCEPTIONS", "BULK_EXCEPTIONS", "errors from the most recent FORALL",
            CompletionKind::Keyword, 155);
      }
      return;
    }
    if (caseGrammar() || anchoredDeclarationGrammar()) return;
    if (routineSite.oracleForallCollection) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return;
    }
    if (oracleCollectionIndexSite || routineSite.oracleForallBoundStart) {
      expect = Expect::Expression;
      expressionSlot = punctuationCompletion = true;
      if (routineSite.oracleForallBoundStart && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        add("INDICES OF", "INDICES OF ", "iterate over populated indices", CompletionKind::Keyword, 150);
        add("VALUES OF", "VALUES OF ", "use a collection of indices", CompletionKind::Keyword, 150);
      }
      return;
    }
    if (routineSite.oracleIterationRefCursor)
      cursorNames(true, false, !*routineSite.oracleIterationRefCursor, !routineSite.oracleCollectionIterationCursor);
    else if (routineSite.oracleCursorForStart || routineSite.postgresCursorForStart)
      cursorNames();
    if (routineSite.oracleIterationControlStart && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const bool reversed = !before.empty() && wordAt(before, before.size() - 1, "REVERSE");
      if (*routineSite.oracleIterationControlStart) {
        expect = Expect::FixedKeywords;
        keywordChoices = reversed ? std::vector<std::string>{"PAIRS OF"} :
                                    std::vector<std::string>{"PAIRS OF", "REVERSE PAIRS OF"};
        return;
      }
      expect = Expect::Expression;
      if (!reversed) {
        if (!routineSite.oracleCursorForStart && !routineSite.oracleIterationRefCursor) cursorNames(false);
        add("REPEAT", "REPEAT", "re-evaluate an iteration expression", CompletionKind::Keyword, 150);
        add("REVERSE", "REVERSE", "reverse an iteration range or collection", CompletionKind::Keyword, 150);
      }
      add("VALUES OF", "VALUES OF", "iterate over collection values", CompletionKind::Keyword, 150);
      add("INDICES OF", "INDICES OF", "iterate over collection indices", CompletionKind::Keyword, 150);
      return;
    }
    if (routineSite.cursorOpenQueryStart) {
      expect = Expect::QueryStart;
      if (dialect == Dialect::PostgreSQL)
        add("EXECUTE", "EXECUTE", "dynamic cursor query", CompletionKind::Keyword, 150);
      if (dialect == Dialect::Oracle) {
        if (!routineSite.oracleCursorOpenStatic) expect = Expect::Expression;
        add("SELECT", "SELECT", "static cursor query", CompletionKind::Keyword, 150);
        add("WITH", "WITH", "static cursor query", CompletionKind::Keyword, 150);
      }
      return;
    }
    for (const auto &name : routineSite.cursorArguments)
      add(name, spelling(name, quotedPrefix) + (routineSite.cursorAssociationPresent ? "" : " => "),
          "cursor parameter", CompletionKind::RoutineParameter, 152);
    if (routineSite.queryForStart && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      expect = Expect::Expression;
      for (auto word : {"SELECT", "WITH"})
        add(word, word, "query loop source", CompletionKind::Keyword, 150);
      if (routineSite.oracleDynamicIteratorStart)
        add("EXECUTE IMMEDIATE", "EXECUTE IMMEDIATE ", "dynamic query loop source", CompletionKind::Keyword, 150);
      if (dialect == Dialect::PostgreSQL)
        for (auto word : {"TABLE", "VALUES", "EXECUTE"})
          add(word, word, "query loop source", CompletionKind::Keyword, 150);
      return;
    }
    if (routineSite.returnQueryStart) {
      if (dialect == Dialect::SQLServer) keywordChoices = {"SELECT", "WITH"};
      else keywordChoices = {"SELECT", "WITH", "VALUES", "TABLE", "EXECUTE"};
      expect = Expect::FixedKeywords;
      return;
    }
    if (nameSite.routineIdentity) {
      expect = Expect::Type;
      punctuationCompletion = true;
      if (catalog && qualifier.empty()) {
        const auto &site = *nameSite.routineIdentity;
        const auto offer = [&](bool procedure) {
          for (const auto &routine : catalog->findRoutines(names, site.name, procedure)) {
            stop();
            if (!routine.parameters || site.index >= routine.parameters->size()) continue;
            const auto &parameter = (*routine.parameters)[site.index];
            if (site.outputOnly != parameter.outputOnly || parameter.typeName.empty() ||
                !nameMatch(parameter.typeName, fold(prefix), false).has_value())
              continue;
            if (catalogTypeFromText(dialect, parameter.typeName))
              add(parameter.typeName, parameter.typeName, "routine overload · " + routine.name,
                  CompletionKind::Type, 150);
          }
        };
        if (site.object != ObjectKind::Procedure) offer(false);
        if (site.object != ObjectKind::Function) offer(true);
      }
      return;
    }
    if (loadableFunctionGrammar() || executeModuleGrammar()) return;
    if (nameSite.sqlServerOutputIntoColumn) {
      sqlServerLocalWriteTarget = nameSite.sqlServerOutputIntoLocal;
      expect = Expect::WriteColumn;
      columnListTarget = nameSite.columnTable;
      if (cursorQuery && cursorQuery->outputInto)
        for (const auto &column : cursorQuery->outputInto->columns) {
          stop();
          assignedColumns.insert(key(column));
        }
      return;
    }
    if (nameSite.sqlServerTableVariable) {
      expect = Expect::Relation;
      return;
    }
    if (nameSite.sqlServerCursorDestination || nameSite.sqlServerWriteVariable) {
      expect = Expect::VariableTarget;
      return;
    }
    if (nameSite.sqlServerCursorUpdateColumns) {
      expect = Expect::CursorUpdateColumn;
      return;
    }
    if (nameSite.cursorName) {
      expect = Expect::FixedKeywords;
      keywordChoices = std::move(nameSite.keywords);
      if (dialect == Dialect::Oracle || dialect == Dialect::Firebird)
        cursorNames(false, dialect == Dialect::Firebird);
      if ((dialect == Dialect::SQLServer && !nameSite.sqlServerGlobalCursor) ||
          dialect == Dialect::PostgreSQL)
        variables(true);
      if (dialect == Dialect::SQLServer && qualifier.empty() && !parameterPrefix)
        for (const auto &[name, global] : routineSite.sqlServerDeclaredCursors) {
          stop();
          if (!nameSite.sqlServerGlobalCursor || global)
            add(name, spelling(name, quotedPrefix), "cursor declared in this routine",
                CompletionKind::Cursor, 148);
        }
      if (dialect == Dialect::SQLServer && declarations && qualifier.empty())
        for (const auto &name : declarations->sqlServerCursorNames(nameSite.sqlServerGlobalCursor,
              options.maxCatalogEntries)) {
          stop();
          const bool variable = !name.empty() && name.front() == '@';
          if (parameterPrefix && !variable) continue;
          add(name, variable ? name : spelling(name, quotedPrefix), "cursor declared in this script",
              CompletionKind::Cursor, 148);
        }
      if (declarations && dialect == Dialect::PostgreSQL && qualifier.empty() && !parameterPrefix) {
        const auto keyword = [&](const std::string &name) {
          static const std::set<std::string> reserved = {
              "all", "from", "in", "next", "prior", "first", "last", "absolute", "relative",
              "forward", "backward"};
          return reserved.count(name);
        };
        for (const auto &name : declarations->cursorNames(options.maxCatalogEntries)) {
          stop();
          add(name, spelling(name, quotedPrefix || keyword(name)), "cursor declared in this script", CompletionKind::Cursor, 145);
        }
      }
      return;
    }
    if (nameSite.preparedName) {
      expect = Expect::FixedKeywords;
      keywordChoices = std::move(nameSite.keywords);
      if (declarations && qualifier.empty() && !parameterPrefix)
        for (const auto &name : declarations->preparedNames(options.maxCatalogEntries)) {
          stop();
          add(name, spelling(name, quotedPrefix), "prepared in this SQL script", CompletionKind::PreparedStatement, 145);
        }
      return;
    }
    if (nameSite.typeName) {
      expect = Expect::Type;
      punctuationCompletion = true;
      return;
    }
    if (mysqlHandlerGrammar()) return;
    if (nameSite.kind == NameCompletionKind::SqlServerDropStatisticsName) {
      if (catalog && !qualifier.empty() && catalog->findTable(names, qualifier)) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        sqlServerStatisticsNames(qualifier);
      } else {
        expect = Expect::Relation;
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::SqlServerAlterIndexName ||
        nameSite.kind == NameCompletionKind::SqlServerStatisticsName) {
      const bool statistics = nameSite.kind == NameCompletionKind::SqlServerStatisticsName;
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (!quotedPrefix) {
          if (statistics) keywordChoices = std::move(nameSite.keywords);
          else keywordChoices.emplace_back("ALL");
        }
        if (catalog) {
          const auto description = [&](const std::string &owner) {
            return owner + (catalog->current() ? "" : " · cached");
          };
          if (!nameSite.columnTable.empty()) {
            if (statistics) sqlServerStatisticsNames(nameSite.columnTable);
            auto indexes = catalog->listTableIndexes(names, nameSite.columnTable, options.maxCatalogEntries + 1);
            result.truncated |= indexes.size() > options.maxCatalogEntries;
            if (indexes.size() > options.maxCatalogEntries) indexes.resize(options.maxCatalogEntries);
            for (const auto &index : indexes) {
              stop();
              add(index, spelling(index, quotedPrefix), description(nameSite.columnTable.back()),
                  CompletionKind::Index, 148);
            }
          } else if (!statistics) {
            auto indexes = catalog->listObjects(names, CatalogObjectKind::Index, options.maxCatalogEntries + 1);
            result.truncated |= indexes.size() > options.maxCatalogEntries;
            if (indexes.size() > options.maxCatalogEntries) indexes.resize(options.maxCatalogEntries);
            for (const auto &index : indexes) {
              stop();
              if (index.database.empty() || key(index.database) == key(names.database))
                add(index.name, spelling(index.name, quotedPrefix), description(index.parent),
                    CompletionKind::Index, 140);
            }
          }
        }
      }
      return;
    }
    if (nameSite.partitionKeyColumns) {
      expect = Expect::ColumnList;
      listColumns = *nameSite.partitionKeyColumns;
      columnListDetail = "partition key column declared in this table";
      return;
    }
    if (!nameSite.postgresTypeAttributeTarget.empty()) {
      expect = Expect::ColumnList;
      columnListDetail = "composite type attribute";
      if (catalog && qualifier.empty())
        if (const auto type = catalog->findPostgresType(names, nameSite.postgresTypeAttributeTarget);
            type && type->postgresType && type->postgresType->composite)
          for (const auto &column : type->postgresType->composite->columns)
            listColumns.push_back(column.name);
      return;
    }
    if (nameSite.kind == NameCompletionKind::PostgresTableIndexName) {
      expect = Expect::FixedKeywords;
      if (qualifier.empty() && !parameterPrefix) {
        addTableIndexCompletions(nameSite.columnTable, {}, nameSite.cockroachExcludedIndexes);
        if (nameSite.cockroachIndexShorthand && options.snippets && !quotedPrefix &&
            prefix.empty() && result.replacement.begin == result.replacement.end) {
          const std::string flags = "{FORCE_INDEX=}";
          add(flags, flags, "指定扫描索引", CompletionKind::Snippet, 139, flags.size() - 1);
          add("{NO_FULL_SCAN}", "{NO_FULL_SCAN}", "禁止全表扫描", CompletionKind::Snippet, 138);
        }
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::PostgresTableTriggerName) {
      expect = Expect::FixedKeywords;
      if (!qualifier.empty() || parameterPrefix || nameSite.columnTable.empty()) return;
      if (!quotedPrefix) keywordChoices = nameSite.keywords;
      if (!catalog) return;
      const auto &table = nameSite.columnTable;
      const auto owner = catalog->findTable(names, table);
      const auto tableSchema = owner ? owner->schema : (table.size() >= 2 ? table[table.size() - 2] : names.schema);
      const auto entries = catalog->listObjects(names, CatalogObjectKind::Trigger, options.maxCatalogEntries + 1);
      result.truncated |= entries.size() > options.maxCatalogEntries;
      for (std::size_t i = 0; i < std::min(entries.size(), options.maxCatalogEntries); ++i) {
        stop();
        const auto &entry = entries[i];
        if (key(entry.parent) == key(table.back()) && (tableSchema.empty() || key(entry.schema) == key(tableSchema)))
          add(entry.name, spelling(entry.name, quotedPrefix), "trigger on " + table.back(), CompletionKind::Trigger, 148);
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::MySqlAlterIndexName) {
      expect = Expect::FixedKeywords;
      if (!parameterPrefix && qualifier.empty()) {
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        if (catalog && !nameSite.columnTable.empty()) {
          const auto indexes = catalog->listTableIndexes(names, nameSite.columnTable, options.maxCatalogEntries + 1);
          result.truncated |= indexes.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; i < std::min(indexes.size(), options.maxCatalogEntries); ++i) {
            stop();
            const auto &index = indexes[i];
            if (asciiUpper(index) != "PRIMARY" || isOlapExtension(options.language.extension))
              add(index, spelling(index, quotedPrefix || asciiUpper(index) == "PRIMARY"),
                  nameSite.columnTable.back(), CompletionKind::Index, 148);
          }
        }
      }
      return;
    }
    if (nameSite.ttlColumns) {
      if (!qualifier.empty() || parameterPrefix) {
        expect = Expect::FixedKeywords;
      } else if (wordAt(before, 0, "CREATE")) {
        expect = Expect::ColumnList;
        listColumns = *nameSite.ttlColumns;
        columnListDetail = dialect == Dialect::TiDB ? "TiDB TTL date column" : "Spanner TTL timestamp column";
      } else {
        expect = Expect::WriteColumn;
        columnListTarget = nameSite.columnTable;
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::MySqlIndexColumn) {
      expect = Expect::ColumnList;
      indexExpressionList = nameSite.mysqlIndexExpression;
      if (!qualifier.empty()) {
        if (!indexExpressionList || qualifier.size() > nameSite.columnTable.size() ||
            !std::equal(qualifier.rbegin(), qualifier.rend(), nameSite.columnTable.rbegin(),
                        [&](const auto &a, const auto &b) { return key(a) == key(b); }))
          return;
      }
      const auto fill = [&](const TableDefinition &table) {
        for (const auto &column : table.columns) {
          stop();
          if (indexExpressionList && dialect == Dialect::MySQL &&
              options.language.extension == SqlExtension::None && column.mysqlAutoIncrement) continue;
          if (listColumns.size() >= options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          appendCatalogColumn(column);
        }
      };
      if (cursorQuery && !cursorQuery->tables.empty() &&
          cursorQuery->tables.back().definition)
        fill(*cursorQuery->tables.back().definition);
      else if (nameSite.mysqlIndexDeclaration || !nameSite.mysqlInlineIndexColumns.empty())
        listColumns = std::move(nameSite.mysqlInlineIndexColumns);
      else if (catalog)
        if (const auto table = catalog->findTable(names, nameSite.columnTable)) fill(*table);
      if (!indexExpressionList)
        if (const auto list = openColumnList()) excludeEarlierListColumns(*list);
      return;
    }
    if (nameSite.sqlServerIndexPartitionExpression) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix && !parameterPrefix && qualifier.empty()) keywordChoices = nameSite.keywords;
      variables();
      functions();
      return;
    }
    if (nameSite.clickHouseInterpolationTarget) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      clickHouseInterpolationColumns();
      return;
    }
    if (nameSite.tiDbHistoricalName || nameSite.tiDbRecoveryDestination) {
      expect = Expect::FixedKeywords;
      if (nameSite.tiDbHistoricalName) {
        punctuationCompletion = true;
        tiDbHistoricalNames(*nameSite.tiDbHistoricalName);
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (dialect == Dialect::MySQL && nameSite.kind == NameCompletionKind::LockRelation &&
        cursorQuery && !cursorQuery->rowLocks.empty()) {
      expect = Expect::FixedKeywords;
      for (const auto &entry : cursorQuery->scope.tables) {
        stop();
        const auto &table = cursorQuery->tables.at(entry.table);
        if (!table.pseudo && (qualifier.empty() ||
            (qualifier.size() == 1 && table.alias.empty() && table.name.size() == 2 &&
             key(table.name.front()) == key(qualifier.front()))))
          add(entry.name, spelling(entry.name, quotedPrefix), "relation in this SELECT", CompletionKind::Alias, 145);
      }
      return;
    }
    if (privilegeGrammar()) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices.insert(keywordChoices.end(), nameSite.keywords.begin(), nameSite.keywords.end());
      return;
    }
    // The synthetic SELECT used to compile a PSQL scalar can suggest query
    // prefixes such as FIRST and SKIP. The editor is in the scalar itself.
    const bool firebirdScalar = routine.ast.firebirdModule && routineQueryContext &&
        routineQueryContext->environment != SemanticEnvironment::Sql && expressionSlot;
    if (!firebirdScalar && qualifier.empty() && !quotedPrefix && !parameterPrefix)
      for (const auto &word : nameSite.expressionKeywords)
        add(word, word + " ", "optional keyword before an expression", CompletionKind::Keyword, 120);
    if (oracleReturningProjection) {
      expect = Expect::Expression;
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        for (const auto &word : nameSite.keywords)
          add(word, word + " ", "Oracle RETURNING row version", CompletionKind::Keyword, 150);
      return;
    }
    if (nameSite.spannerChangeReadFunction && catalog && !parameterPrefix) {
      const bool postgres = options.language.extension == SqlExtension::SpannerPostgres;
      if (qualifier.empty() || (postgres && qualifier.size() == 1 && qualifier.front() == "spanner")) {
        auto scope = names;
        if (postgres) scope.schema = "public";
        for (const auto &stream : catalog->listObjects(scope, CatalogObjectKind::ChangeStream, options.maxCatalogEntries)) {
          stop();
          const auto name = (postgres ? "read_json_" : "READ_") + stream.name;
          const bool quoted = quotedPrefix || (postgres && canonicalIdentifier(dialect, name, false) != name);
          const std::string schema = postgres && qualifier.empty() ? "spanner." : "";
          const auto label = schema + name;
          const auto insertion = schema + spelling(name, quoted);
          add(label, insertion + "()", "Spanner change stream", CompletionKind::Function, 152,
              insertion.size() + 1, 0, {std::size_t(-1), std::size_t(-1)},
              fold(prefix).rfind("READ", 0) == 0 ? name : label);
        }
      }
    }
    if (nameSite.kind == NameCompletionKind::VerticaProjection) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      objectKind = CatalogObjectKind::Projection;
      expect = Expect::CatalogObject;
      return;
    }
    if (nameSite.kind == NameCompletionKind::SpannerStreamRelation ||
        nameSite.kind == NameCompletionKind::SpannerChangeStream) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      objectKind = nameSite.kind == NameCompletionKind::SpannerStreamRelation
          ? CatalogObjectKind::Table : CatalogObjectKind::ChangeStream;
      expect = Expect::CatalogObject;
      return;
    }
    if (nameSite.exasolPreferenceExpression) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        for (const auto &word : nameSite.keywords)
          add(word, word, "Exasol Skyline preference", CompletionKind::Keyword, 145);
      expect = Expect::Expression;
      punctuationCompletion = true;
      return;
    }
    if (!nameSite.keywords.empty() && !firebirdScalar) {
      if (nameSite.kind == NameCompletionKind::Table &&
          (options.language.extension == SqlExtension::Spanner || options.language.extension == SqlExtension::SpannerPostgres)) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, "Spanner interleave clause", CompletionKind::Keyword, 150);
        objectKind = CatalogObjectKind::Table;
        expect = Expect::CatalogObject;
        return;
      }
      if (nameSite.kind == NameCompletionKind::MaterializedView) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, "materialized view option", CompletionKind::Keyword, 150);
        objectKind = CatalogObjectKind::MaterializedView;
        expect = Expect::CatalogObject;
        return;
      }
      const bool triggerTarget = nameSite.kind == NameCompletionKind::Relation && dialect == Dialect::SQLServer &&
          (wordAt(before, 0, "ENABLE") || wordAt(before, 0, "DISABLE")) && wordAt(before, 1, "TRIGGER");
      if (nameSite.kind == NameCompletionKind::LockRelation || triggerTarget) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, triggerTarget ? "SQL Server trigger scope" : "table lock clause", CompletionKind::Keyword, 150);
        expect = Expect::Relation;
        return;
      }
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      punctuationCompletion = nameSite.keywordPunctuation;
      expect = Expect::FixedKeywords;
      return;
    }
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachReturningNothing) &&
        cursorQuery && (cursorQuery->kind == StatementKind::Insert || cursorQuery->kind == StatementKind::Update ||
                        cursorQuery->kind == StatementKind::Delete) &&
        !before.empty() && wordAt(before, before.size() - 1, "RETURNING") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix)
      add("NOTHING", "NOTHING", "return no result rows", CompletionKind::Keyword, 145);
    if (!nameSite.sqlServerExecKeywords.empty()) {
      keywordChoices = std::move(nameSite.sqlServerExecKeywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (nameSite.sqlServerExecResultType) {
      expect = Expect::Type;
      return;
    }
    if (routineSite.preparedNameTarget) {
      if (qualifier.empty() && !parameterPrefix)
        for (const auto &name:routineSite.preparedNames)
          add(name,spelling(name,quotedPrefix),"prepared in this procedure",CompletionKind::PreparedStatement,145);
      expect=Expect::FixedKeywords;
      return;
    }
    if (routineSite.labelTarget) {
      if (qualifier.empty() && !parameterPrefix) {
        for (const auto &[label,loop]:routineSite.labels)
          add(label,spelling(label,quotedPrefix),loop?"loop label":"block label",CompletionKind::Label,150);
        if (!quotedPrefix) keywordChoices = std::move(routineSite.keywords);
      }
      expect=Expect::FixedKeywords;
      return;
    }
    using AssignmentDefault = RoutineCompletionSite::AssignmentDefault;
    if (routineSite.mysqlAssignmentDefault && routineSite.mysqlAssignmentDefault != AssignmentDefault::Unavailable &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto detail = routineSite.mysqlAssignmentDefault == AssignmentDefault::MariaDbTriggerField
          ? "native MariaDB trigger field initialization" : "re-evaluate the declared variable default";
      add("DEFAULT", "DEFAULT", detail, CompletionKind::Keyword, 135);
    }
    if (routineSite.variableTarget) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices=std::move(routineSite.keywords);
      expect=Expect::VariableTarget;
      return;
    }
    if (routine.ast.firebirdModule && !before.empty() && isSymbol(before.back(), ":")) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return;
    }
    if (((!quotedPrefix && !routineSite.keywords.empty()) || !routineSite.conditionNames.empty()) &&
        !parameterPrefix && qualifier.empty()) {
      if (!quotedPrefix) keywordChoices=std::move(routineSite.keywords);
      for (const auto &condition:routineSite.conditionNames)
        add(condition,spelling(condition,quotedPrefix),"declared SQLSTATE condition",CompletionKind::Variable,145);
      expect=Expect::FixedKeywords;
      return;
    }
    if (routineSite.scalarVariable) {
      expect=Expect::ScalarVariable;
      return;
    }
    if (!routineSite.mariaDbTriggerUpdateColumnTable.empty()) {
      expect = Expect::WriteColumn;
      columnListTarget = std::move(routineSite.mariaDbTriggerUpdateColumnTable);
      return;
    }
    if (routineSite.triggerRelation) {
      expect = Expect::Relation;
      nameSite.kind = NameCompletionKind::Relation;
      return;
    }
    if (routine.ast.damengTrigger && (parameterPrefix ||
        (!qualifier.empty() && !qualifier.front().empty() && qualifier.front().front() == ':'))) {
      expect = parameterPrefix && routineSite.statement && !routineSite.damengTriggerCondition
          ? Expect::VariableTarget : Expect::ScalarVariable;
      return;
    }
    if (routine.ast.damengTrigger && routineSite.damengTriggerCondition) {
      expect = Expect::Expression;
      return;
    }
    if (routineSite.cursorName) {
      expect = Expect::CursorName;
      if (dialect == Dialect::PostgreSQL) {
        variables(true);
      }
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Firebird)
        for (const auto &word : routineSite.cursorKeywords)
          add(word, word, "cursor direction", CompletionKind::Keyword, 142);
      return;
    }
    if (routineSite.oraclePackageName) {
      expect = Expect::CatalogObject;
      objectKind = CatalogObjectKind::Package;
      return;
    }
    if (routineSite.oracleProcedureName && !qualifier.empty()) {
      expect = Expect::Procedure;
      return;
    }
    if (routineSite.statement && !quotedPrefix && !parameterPrefix &&
        qualifier.empty()) {
      if (!afterRoutineEnd) {
        if (routineSite.sqlServerLoopJump) {
          add("BREAK", "BREAK;", "exit the innermost WHILE", CompletionKind::Keyword, 150);
          add("CONTINUE", "CONTINUE;", "restart the innermost WHILE", CompletionKind::Keyword, 150);
        }
        expect = Expect::Statement;
        return;
      }
      if (routineSite.closingKeyword) {
        expect = Expect::FixedKeywords;
        endRoutineBlockCompletion(*routineSite.closingKeyword, true);
        return;
      }
    }
    if (unpivotInputGrammar() || unpivotHeaderGrammar() || pivotGrammar()) return;
    if (sqlServerOutput) {
      if (cursorQuery->kind==StatementKind::Merge && qualifier.empty() && !parameterPrefix && !quotedPrefix)
        add("$action","$action","MERGE action · nvarchar(10)",CompletionKind::Column,155);
      return;
    }
    if (nameSite.derbyTrigger) {
      const auto &site = *nameSite.derbyTrigger;
      const auto contains = [&](const auto &aliases, std::string_view name) {
        return std::find(aliases.begin(), aliases.end(), name) != aliases.end();
      };
      if (qualifier.size() == 1 && (contains(site.rows, qualifier.front()) || contains(site.tables, qualifier.front()))) {
        if (std::none_of(visible.begin(), visible.end(), [&](const auto &relation) {
              return relation.alias == qualifier.front() && relation.table.definition && !relation.table.pseudo;
            })) {
          expect = Expect::WriteColumn;
          columnListTarget = site.target;
          return;
        }
      } else if (qualifier.empty()) {
        for (const auto &name : site.rows)
          add(name, spelling(name, quotedPrefix) + qualifierSuffix(), "Derby transition row", CompletionKind::Alias, 145);
        if (nameSite.kind == NameCompletionKind::Table || nameSite.kind == NameCompletionKind::Relation)
          for (const auto &name : site.tables)
            add(name, spelling(name, quotedPrefix), "Derby transition table", CompletionKind::Table, 145);
      }
    }
    if (nameSite.postgresTriggerWhen) {
      const auto &site = *nameSite.postgresTriggerWhen;
      if (qualifier.empty()) {
        if (site.oldRow) add("old", "old.", "trigger row before the change", CompletionKind::Table, 141);
        if (site.newRow) add("new", "new.", "trigger row after the change", CompletionKind::Table, 141);
        punctuationCompletion = true;
      } else {
        const auto &row = qualifier.front();
        if (qualifier.size() == 1 && ((row == "old" && site.oldRow) || (row == "new" && site.newRow))) {
          expect = Expect::WriteColumn;
          columnListTarget = site.table;
        } else expect = Expect::FixedKeywords;
        return;
      }
    }
    if (oracleMacroOperandGrammar()) return;
    if (rowSourceArgument) {
      namedCallArgumentGrammar();
      return;
    }
    if (usingJoin) {
      expect = Expect::JoinColumn;
      return;
    }
    if (sqliteMaintenanceGrammar() || tableIndexHintGrammar() || postgresCteTraversalGrammar()) return;
    if (triggerRowGrammar() || constraintColumnGrammar() || indexColumnGrammar() ||
        conflictColumnGrammar() || conflictAssignmentGrammar() || openGaussDuplicateGrammar() || conflictActionGrammar() ||
        postgresReturningGrammar() || postgresIdentityOverrideGrammar() ||
        outputIntoGrammar() || writeColumnGrammar() || referenceColumnGrammar()) return;
    aliasClause = aliasClauseAtCursor();
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        !quotedPrefix && qualifier.empty() && before.size() >= 2 &&
        wordAt(before, before.size() - 1, "DISTINCT") &&
        wordAt(before, before.size() - 2, "SELECT"))
      add("ON", "ON ()", "select one row per key", CompletionKind::Keyword, 170, 4);
    if (aliasClause == AliasClause::OrderBy && (cursorQuery->setOperation || cursorQuery->mySqlQueryGroup)) {
      expect = Expect::OutputColumn;
      return;
    }
    if (options.language.extension == SqlExtension::StarRocks &&
        !quotedPrefix && qualifier.empty() && !parameterPrefix) {
      const bool viewCommand = wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER");
      if (before.size() == 1 && wordAt(before, 0, "CANCEL")) {
        keywordChoices = {"REFRESH MATERIALIZED VIEW"};
        expect = Expect::FixedKeywords;
        return;
      }
      if (before.size() == 1 && viewCommand)
        add("MATERIALIZED VIEW", "MATERIALIZED VIEW ", "StarRocks materialized view", CompletionKind::Keyword, 140);
      if (viewCommand && before.size() == 2 && wordAt(before, 1, "MATERIALIZED")) {
        keywordChoices = {"VIEW"};
        expect = Expect::FixedKeywords;
        return;
      }
    }
    if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
        before.size() == 1 && (wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP")) &&
        !quotedPrefix && qualifier.empty() && !parameterPrefix)
      add("VIEW", "VIEW ", "PostgreSQL 视图", CompletionKind::Keyword, 140);
    if (isOlapExtension(options.language.extension) && before.size() == 1 && wordAt(before, 0, "DROP") &&
        !quotedPrefix && qualifier.empty() && !parameterPrefix)
      add("MATERIALIZED VIEW", "MATERIALIZED VIEW ", "DROP MATERIALIZED VIEW", CompletionKind::Keyword, 140);
    if (mysqlPartitionGrammar() || vendorTableGrammar() || distributionGrammar()) return;
    if(inspectionGrammar())return;
    if (namedCallArgumentGrammar() || groupConcatGrammar() || oracleListAggGrammar() || orderedSetGrammar()) return;
    if(windowReferenceGrammar() || windowGrammar())return;
    if(fetchGrammar())return;
    if(pgDiagnosticsGrammar())return;
    if(selectIntoGrammar())return;
    if(temporalGrammar())return;
    if (mysqlViewHeaderGrammar()) return;
    if (alterTableGrammar()) return;
    switch (nameSite.kind) {
    case NameCompletionKind::AliasDeclaration:
    case NameCompletionKind::SpannerStreamRelation:
    case NameCompletionKind::SpannerChangeStream:
      return;
    case NameCompletionKind::TableColumn:
      expect = Expect::WriteColumn;
      for (const auto &column : nameSite.oracleViewKeyColumns) assignedColumns.insert(key(column));
      for (const auto &column : nameSite.oracleMergeInsertColumns) assignedColumns.insert(key(column));
      if (nameSite.oracleAssignmentTarget && cursorQuery && cursorQuery->kind == StatementKind::Merge) {
        for (const auto &column : cursorQuery->oracleMergeOnColumns) assignedColumns.insert(key(column));
        for (const auto &clause : cursorQuery->mergeClauses) {
          for (const auto &assignment : clause.assignments) {
            stop();
            for (const auto id : assignment.targets) {
              const auto &target = cursorQuery->expressions.at(id);
              if (!target.name.empty()) assignedColumns.insert(key(target.name.back()));
            }
          }
        }
      }
      if (nameSite.spannerStreamSelectedColumns)
        for (const auto &column : *nameSite.spannerStreamSelectedColumns) assignedColumns.insert(key(column));
      if (qualifier.empty() || (qualifier.size() == 1 && key(qualifier.front()) == key(nameSite.columnAlias)))
        columnListTarget = std::move(nameSite.columnTable);
      return;
    case NameCompletionKind::Procedure:
      expect = Expect::Procedure;
      return;
    case NameCompletionKind::TriggerFunction:
      expect = Expect::TriggerFunction;
      return;
    case NameCompletionKind::FunctionObject:
    case NameCompletionKind::ProcedureObject:
      objectKind = nameSite.kind == NameCompletionKind::FunctionObject
          ? CatalogObjectKind::Function : CatalogObjectKind::Procedure;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::RoutineObject:
      expect = Expect::RoutineObject;
      return;
    case NameCompletionKind::QualifiedRelationColumn:
      if (catalog && catalog->findTable(names, nameSite.columnTable)) {
        expect = Expect::WriteColumn;
        columnListTarget = std::move(nameSite.columnTable);
      } else {
        expect = Expect::Relation;
      }
      return;
    case NameCompletionKind::MySqlAlterIndexName:
    case NameCompletionKind::MySqlIndexColumn:
    case NameCompletionKind::PostgresTableIndexName:
    case NameCompletionKind::PostgresTableTriggerName:
    case NameCompletionKind::VerticaProjection:
    case NameCompletionKind::SqlServerAlterIndexName:
    case NameCompletionKind::SqlServerStatisticsName:
    case NameCompletionKind::SqlServerDropStatisticsName:
      return;
    case NameCompletionKind::SqlServerAlterIndexRelation:
    case NameCompletionKind::LockRelation:
    case NameCompletionKind::RowSource:
    case NameCompletionKind::RowFunction:
    case NameCompletionKind::TableQuery:
    case NameCompletionKind::Relation:
      expect = Expect::Relation;
      return;
    case NameCompletionKind::IndexRelation:
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      objects(CatalogObjectKind::Table);
      objects(CatalogObjectKind::MaterializedView);
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix && !before.empty() &&
          wordAt(before, before.size() - 1, "ON"))
        add("ONLY", "ONLY ", "index this relation without descendants", CompletionKind::Keyword, 140);
      return;
    case NameCompletionKind::Table:
      objectKind = CatalogObjectKind::Table;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::View:
      objectKind = CatalogObjectKind::View;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Schema:
      objectKind = CatalogObjectKind::Schema;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Database:
      objectKind = CatalogObjectKind::Database;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Sequence:
      objectKind = CatalogObjectKind::Sequence;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::TypeObject:
      objectKind = CatalogObjectKind::Type;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::MaterializedView:
      objectKind = CatalogObjectKind::MaterializedView;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Package:
      objectKind = CatalogObjectKind::Package;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::UpdateAssignmentTarget:
    case NameCompletionKind::MySqlHandlerName:
    case NameCompletionKind::MySqlHandlerIndex:
    case NameCompletionKind::OracleSynonym:
    case NameCompletionKind::OracleSynonymTarget:
    case NameCompletionKind::OracleIndexName:
    case NameCompletionKind::OracleDatabaseLink:
    case NameCompletionKind::PostgresForeignWrapper:
    case NameCompletionKind::PostgresForeignServer:
    case NameCompletionKind::PostgresEventTrigger:
    case NameCompletionKind::PostgresEventTriggerFunction:
    case NameCompletionKind::OceanBaseTableGroup:
    case NameCompletionKind::MySqlAccount:
    case NameCompletionKind::None:
      break;
    }
    if (routineHeader && (expressionSlot || nameSite.expression)) return;
    if (nameSite.expression && !nameSite.duckDbMacroParameters.empty()) {
      expect = Expect::Expression;
      return;
    }
    if (duckDbColumnSelectorGrammar() || duckDbWildcardGrammar() || wildcardExclusionGrammar() || dorisWildcardContinuation() || starRocksQualifyGrammar() ||
        objectGrammar()) return;
    if(rowOrdinalityGrammar() || selectContinuationGrammar())return;
    const auto boundary = [](const Token &token) {
      if (token.kind == TokenKind::Symbol) return token.value == ";";
      if (token.kind != TokenKind::Word) return false;
      const auto word = fold(token.value);
      return word == "BEGIN" || word == "THEN" || word == "ELSE" ||
             word == "LOOP" || word == "DO" || word == "TRY" || word == "CATCH";
    };
    if (before.empty() ||
        (before.back().kind == TokenKind::Symbol && before.back().value == ";") ||
        (routineHeader && boundary(before.back()))) {
      expect=Expect::Statement;
      return;
    }
    auto last = fold(before.back().value);
    std::string previous =
        before.size() > 1 ? fold(before[before.size() - 2].value) : "";
    if (routineHeader && (mysql(dialect) || dialect == Dialect::SQLServer) &&
        last == "SET" && before.back().kind == TokenKind::Word && before.size() > 1 &&
        boundary(before[before.size() - 2])) {
      expect = Expect::VariableTarget;
      return;
    }
    const bool arrayQuery=dialect==Dialect::PostgreSQL && previous=="ARRAY" &&
        before.size()>1 && before[before.size()-2].kind==TokenKind::Word;
    if (last=="(" && (previous=="AS" || previous=="FROM" || previous=="JOIN" ||
                       (dialect == Dialect::SQLServer && previous == "APPLY") || arrayQuery)) {
      expect=Expect::QueryStart;
      return;
    }
    // A completed expression probe is stronger evidence than a preceding
    // FROM, especially after a subquery or a comma in a sort/group list.
    if ((expressionSlot || nameSite.sqlServerMethodReceiver) && (last == "." || last == ",")) {
      expect = Expect::Expression;
      return;
    }
    std::string clause;
    for (std::size_t i = 0; i < before.size(); ++i) {
      const auto &t = before[i];
      if (isSymbol(t, ";")) {
        clause.clear();
        continue;
      }
      if (t.kind != TokenKind::Word) continue;
      auto u = fold(t.value);
      if (u == "SELECT" || u == "FROM" || u == "WHERE" || u == "ON" || u == "HAVING" ||
          ((u == "GROUP" || u == "ORDER") && wordAt(before, i + 1, "BY")) ||
          u == "JOIN" || (dialect == Dialect::SQLServer && u == "APPLY") || u == "TABLE" ||
          u == "SET" || u == "VALUES" || u == "RETURNING" ||
          u == "CALL" || u == "EXEC" || u == "EXECUTE" ||
          ((dialect == Dialect::Exasol || dialect == Dialect::Oracle) &&
           ((u == "START" && wordAt(before, i + 1, "WITH")) ||
            (u == "CONNECT" && wordAt(before, i + 1, "BY")))))
        clause = u;
    }
    if (dialect != Dialect::SQLite && dialect != Dialect::TiDB && dialect != Dialect::SQLServer &&
        (last == "CALL" || (last == "." && clause == "CALL")))
      expect = Expect::Procedure;
    else if (last == "CREATE" || (last == "REPLACE" && previous == "OR"))
      expect = Expect::CreateObject;
    else if (last == "FROM" || last == "JOIN" || (dialect == Dialect::SQLServer && last == "APPLY") || last == "UPDATE" ||
             last == "INTO" || last == "REFERENCES" || last == "TABLE" ||
             last == "VIEW" || (last == "," && clause == "FROM"))
      expect = Expect::Relation;
    else if (last == "." && (clause == "FROM" || clause == "JOIN" || clause == "APPLY" || clause == "TABLE"))
      expect = Expect::Relation;
    else if (before.size() > 1 && ident(before.back()) &&
             (previous == "(" || previous == "," || previous == "DECLARE") &&
             std::any_of(before.begin(), before.end(), [](const auto &t) {
               return fold(t.value) == "CREATE" || fold(t.value) == "DECLARE";
             }))
      expect = Expect::Type;
  }
  void endRoutineBlockCompletion(RoutineEnd end, bool afterEnd) {
    const std::string word(routineEndKeyword(end));
    auto range = result.replacement;
    const auto close = "END " + word + ";";
    auto insert = close;
    if (afterEnd) {
      // Leave existing comments and line breaks outside the edit.
      if (skipHorizontal(before.back().range.end) == range.begin)
        range.begin = before.back().range.begin;
      else
        insert = word + ";";
    }
    const auto nextCode = [&](std::size_t at) {
      const auto first = std::lower_bound(tokens.begin(), tokens.end(), at,
          [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
      return std::find_if(first, tokens.end(), [](const Token &t) { return t.kind != TokenKind::Comment; });
    };
    auto next = nextCode(range.end);
    if (!afterEnd && next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == word) {
      const auto tail = nextCode(next->range.end);
      if (next->range.begin == skipHorizontal(range.end)) {
        range.end = next->range.end;
        next = tail;
      } else if (tail != tokens.end() && isSymbol(*tail, ";") &&
                 !std::binary_search(clientSeparators.begin(), clientSeparators.end(), tail->range.begin)) {
        // EN| /* note */ IF; already has the correct suffix.
        insert = "END";
      }
    }
    if (next != tokens.end() && isSymbol(*next, ";") &&
        !std::binary_search(clientSeparators.begin(), clientSeparators.end(), next->range.begin)) {
      if (next->range.begin == skipHorizontal(range.end)) range.end = next->range.end;
      else insert.pop_back(); // existing semicolon follows a comment or line break
    }
    add(close, insert, "close the procedural " + word + " block",
        CompletionKind::Keyword, 200, std::string::npos, 0, range,
        afterEnd ? word + ";" : "");
  }
  void ifStatementCompletion() {
    const auto after = skipHorizontal(result.replacement.end);
    const bool lineEnd = after == source.size() || source[after] == '\n' || source[after] == '\r';
    if (!options.snippets || !lineEnd) {
      add("IF", after == result.replacement.end ? "IF " : "IF",
          "procedural IF statement", CompletionKind::Keyword, 170);
      return;
    }
    const auto begin = result.replacement.begin;
    const auto newline = begin ? source.find_last_of("\r\n", begin - 1) : std::string::npos;
    const auto eol = after < source.size() ? after : newline;
    const std::string lineBreak = eol == std::string::npos ? "\n" :
        source[eol] == '\r' ? (source.compare(eol, 2, "\r\n") == 0 ? "\r\n" : "\r") :
        (eol && source[eol - 1] == '\r' ? "\r\n" : "\n");
    const auto line = newline == std::string::npos ? 0 : newline + 1;
    const auto indent = source.substr(line, skipHorizontal(line) - line);
    if (dialect == Dialect::Firebird)
      add("IF", "IF (condition) THEN" + lineBreak + indent + "BEGIN" + lineBreak +
                    indent + "  " + lineBreak + indent + "END",
          "procedural IF statement", CompletionKind::Snippet, 170, 4, 9);
    else
      add("IF", "IF condition THEN" + lineBreak + indent + "  " + lineBreak + indent + "END IF;",
          "procedural IF statement", CompletionKind::Snippet, 170, 3, 9);
  }
  std::shared_ptr<const TableDefinition> definition(const VisibleRelation &relation) {
    // The bound model already owns an immutable definition. Do not copy
    // every column and comment just to search for a few candidate names.
    if (relation.table.definition) return relation.table.definition;
    auto fallback = lookupDefinition(relation);
    return fallback ? std::make_shared<const TableDefinition>(std::move(*fallback)) : nullptr;
  }
  std::optional<TableDefinition> lookupDefinition(const VisibleRelation &relation) {
    if (relation.table.sqlServerTableVariable || relation.table.oracleDatabaseLink) return {};
    if (names.cockroachTransactionTimestamp || (cursorQuery && cursorQuery->context.cockroachHistoricalRead))
      return {};
    if (catalog && !(sqlServerOutput && relation.table.pseudo)) {
      if (relation.table.informixLocation) {
        if (relation.table.informixLocation->server) return {};
        auto lookup = names;
        if (relation.table.informixLocation->database) lookup.database = *relation.table.informixLocation->database;
        return catalog->findTable(lookup, relation.table.name);
      }
      if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None)
        if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
          return script->resolveOracleRelation(names, relation.table.name).table;
      if (dialect == Dialect::SQLServer && relation.table.name.size() == 3 && relation.table.name[1].empty()) {
        const auto resolved = sqlServerRelationCatalogName(relation.table.name, names);
        if (resolved.empty()) return {};
        return catalog->findTable(names, resolved);
      }
      return catalog->findTable(names, relation.table.name);
    }
    return {};
  }
  struct JoinField {
    const ColumnDefinition *definition;
    std::size_t count;
    bool merged = false;
  };
  using JoinFields = std::map<std::string, JoinField>;
  std::string joinColumnKey(const std::string &name) const {
    const bool insensitive = mysql(dialect) || detail::foldQueryNames(dialect, options.language.extension) ||
        (catalog && catalog->columnNameEquals("a", "A"));
    return insensitive ? fold(name) : name;
  }
  // Reuse the same output shape for USING lists and unqualified references.
  // A name merged lower in the tree may become ambiguous again higher up.
  std::optional<JoinFields> joinFields(const ModelStatement &query, RelationId id,
                                       std::size_t &inspected, std::size_t depth = 0) {
    stop();
    if (!id || id > query.relations.size() || depth >= options.language.limits.nesting)
      return {};
    const auto &relation = query.relations[id - 1];
    if (!relation.left) {
      const auto &table = query.tables.at(relation.table);
      if (!table.definition || !table.definition->complete) return {};
      JoinFields fields;
      for (const auto &column : table.definition->columns) {
        stop();
        if (++inspected > options.maxCatalogEntries) {
          result.truncated = true;
          return {};
        }
        auto field = fields.try_emplace(joinColumnKey(column.name), JoinField{&column, 0}).first;
        ++field->second.count;
      }
      return fields;
    }
    auto left = joinFields(query, relation.left, inspected, depth + 1);
    if (!left) return {};
    auto right = joinFields(query, relation.right, inspected, depth + 1);
    if (!right) return {};
    std::set<std::string> merged;
    for (const auto &name : relation.usingColumns) merged.insert(joinColumnKey(name));
    for (const auto &[name, field] : *right) {
      stop();
      const auto [existing, fresh] = left->try_emplace(name, field);
      if (fresh) continue;
      auto &other = existing->second;
      const bool natural = relation.natural && (dialect != Dialect::SQLite ||
          (!other.definition->hidden && !field.definition->hidden));
      if ((natural || merged.count(name)) && other.count == 1 && field.count == 1)
        other.merged = true;
      else
        other.count += field.count;
    }
    return left;
  }
  void mergedJoinColumns(const std::set<std::string> &locals) {
    if (!cursorQuery || !visibleJoinRoot || cursorQuery->kind != StatementKind::Select ||
        std::none_of(cursorQuery->relations.begin(), cursorQuery->relations.end(), [](const auto &join) {
          return join.natural || !join.usingColumns.empty();
        })) return;
    std::size_t inspected = 0;
    const auto fields = joinFields(*cursorQuery, visibleJoinRoot, inspected);
    if (!fields) return;
    for (const auto &entry : *fields) {
      stop();
      const auto &field = entry.second;
      if (!field.merged || field.count != 1) continue;
      const auto &label = field.definition->name;
      if (!locals.count(key(label)))
        add(label, spelling(label, quotedPrefix), "merged join column", CompletionKind::Column, 131);
    }
  }
  void joinColumns() {
    std::size_t inspected = 0;
    auto left = joinFields(*usingQuery, usingJoin->left, inspected);
    auto right = joinFields(*usingQuery, usingJoin->right, inspected);
    if (!left || !right) return;
    std::set<std::string> used;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    for (const auto &name : usingJoin->usingColumns)
      if (name != identifierMarker) used.insert(joinColumnKey(name));
    for (const auto &[name, field] : *left) {
      stop();
      auto match = right->find(name);
      if (field.count != 1 || match == right->end() || match->second.count != 1 || used.count(name))
        continue;
      const auto &label = field.definition->name;
      add(label, spelling(label, quotedPrefix), "column on both sides of the join",
          CompletionKind::Column, 130);
    }
  }
  void clickHouseInterpolationColumns() {
    if (!cursorQuery || !qualifier.empty() || parameterPrefix) return;
    const auto &query = *cursorQuery;
    std::set<std::string> used;
    const auto skipColumn = [&](const ModelExpression &expression) {
      if (expression.kind == ExprKind::Name && !expression.name.empty())
        used.insert(expression.name.back());
    };
    for (const auto &order : query.orderBy) {
      stop();
      if (!order.clickHouseFill) continue;
      const auto &key = query.expressions.at(order.expression);
      skipColumn(key);
      if (key.outputColumn && *key.outputColumn < query.projections.size()) {
        const auto &projection = query.projections[*key.outputColumn];
        used.insert(projection.alias);
        skipColumn(query.expressions.at(projection.expression));
      }
    }
    if (query.clickHouseInterpolation)
      for (const auto &item : query.clickHouseInterpolation->items) {
        stop();
        skipColumn(query.expressions.at(item.target));
      }
    std::map<std::string, unsigned> occurrences;
    std::size_t examined = 0;
    for (const auto &relation : visible) {
      if (const auto table = definition(relation)) {
        for (const auto &column : table->columns) {
          stop();
          if (examined == options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          ++examined;
          ++occurrences[column.name];
        }
      }
    }
    for (const auto &projection : query.projections) {
      stop();
      if (!projection.alias.empty() && !used.count(projection.alias))
        add(projection.alias, spelling(projection.alias, quotedPrefix), "SELECT output to interpolate",
            CompletionKind::Column, 140);
    }
    for (const auto &[column, count] : occurrences)
      if (count == 1 && !used.count(column))
        add(column, spelling(column, quotedPrefix), "column to interpolate", CompletionKind::Column, 130);
  }
  void sqlServerStatisticsNames(const std::vector<std::string> &table) {
    auto statistics = catalog->listTableStatistics(names, table, options.maxCatalogEntries + 1);
    result.truncated |= statistics.size() > options.maxCatalogEntries;
    if (statistics.size() > options.maxCatalogEntries) statistics.resize(options.maxCatalogEntries);
    for (const auto &statistic : statistics) {
      stop();
      add(statistic, spelling(statistic, quotedPrefix), table.back() + " · statistics",
          CompletionKind::Statistic, 149);
    }
  }
  bool groupingAlias(ExprId root, bool groupKey) {
    std::vector<ExprId> pending{root};
    for (std::size_t visits = 0; !pending.empty(); ++visits) {
      if (visits == 128) return false;
      stop();
      const auto id = pending.back();
      pending.pop_back();
      const auto &expr = cursorQuery->expressions.at(id);
      if (expr.query || expr.window || expr.localSymbol || expr.outputColumn) return false;
      switch (expr.kind) {
      case ExprKind::Name:
        if (!expr.binding || expr.binding->scope != cursorQuery->id) return false;
        break;
      case ExprKind::Call: {
        const auto kind = callKind(expr, dialect);
        if (kind != RoutineKind::Scalar && (groupKey || kind != RoutineKind::Aggregate)) return false;
        break;
      }
      case ExprKind::Star:
        if (groupKey || id == root) return false;
        break;
      case ExprKind::Number: case ExprKind::String: case ExprKind::Null: case ExprKind::TypedLiteral:
      case ExprKind::Binary: case ExprKind::Unary: case ExprKind::Cast: case ExprKind::TypeAnnotation: case ExprKind::Case:
      case ExprKind::IsNull: case ExprKind::Between: case ExprKind::In:
        break;
      default: return false;
      }
      pending.insert(pending.end(), expr.operands.begin(), expr.operands.end());
    }
    return true;
  }
  void exasolLocalAliases() {
    if (!cursorQuery || cursorQuery->kind != StatementKind::Select) return;
    if (cursorQuery->projections.size() > options.maxCatalogEntries) {
      result.truncated = true;
      return;
    }
    std::map<std::string_view, const ModelExpression *> members;
    for (const auto &projection : cursorQuery->projections) {
      stop();
      const auto &expression = cursorQuery->expressions.at(projection.expression);
      const auto name = exasolProjectionName(projection, expression);
      if (name.empty()) continue;
      const auto [it, inserted] = members.emplace(name, &expression);
      if (!inserted) it->second = nullptr;
    }
    for (const auto &[name, value] : members) {
      stop();
      if (!value) continue;
      const std::string alias(name);
      add(alias, spelling(alias, quotedPrefix), "SELECT alias in the current Exasol query", CompletionKind::Alias, 155);
    }
  }
  void outputAliases() {
    for (const auto &name : clickHouseAliases)
      add(name, spelling(name, quotedPrefix), "ClickHouse scalar WITH alias", CompletionKind::Column, 146);
    if (aliasClause == AliasClause::None) return;
    if (cursorQuery->mySqlQueryGroup) {
      const auto &output = cursorQuery->tables.front().definition;
      if (!output) return;
      if (output->columns.size() > options.maxCatalogEntries) {
        result.truncated = true;
        return;
      }
      std::map<std::string, std::size_t> counts;
      for (const auto &column : output->columns) {
        stop();
        ++counts[fold(column.name)];
      }
      for (const auto &column : output->columns) {
        stop();
        if (!column.name.empty() && counts.at(fold(column.name)) == 1)
          add(column.name, spelling(column.name, quotedPrefix), "parenthesized query output", CompletionKind::Column, 145);
      }
      return;
    }
    const bool grouping = aliasClause == AliasClause::GroupBy;
    const bool having = aliasClause == AliasClause::Having;
    const bool oracleGrouping = dialect == Dialect::Oracle && (grouping || having);
    const bool nativePg = dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None;
    const bool expressionGrouping = oracleGrouping || (mysql(dialect) && (grouping || having)) ||
                                    (nativePg && grouping);
    const bool oraclePositions = oracleGrouping && grouping && !quotedPrefix &&
        cursorQuery->context.oracleGroupByPositionEnabled &&
        featureStatus(dialect, options.language, SqlFeature::OracleGroupingPositions) == FeatureStatus::Available &&
        std::none_of(cursorQuery->projections.begin(), cursorQuery->projections.end(), [&](const auto &p) {
          return cursorQuery->expressions.at(p.expression).kind == ExprKind::Star;
        });
    const auto nameKey = [&](const std::string &name) { return joinColumnKey(name); };
    std::set<std::string> inputNames;
    std::size_t inspected = 0;
    if (grouping || having) {
      // As in bindAlias(), a grouped input takes precedence in MySQL
      // HAVING, but an ungrouped column need not shadow a projected alias.
      const bool groupedInputsOnly = having && mysql(dialect);
      if (groupedInputsOnly)
        for (auto id : cursorQuery->groupBy) {
          stop();
          const auto &group = cursorQuery->expressions.at(id);
          if (group.binding && !group.name.empty()) inputNames.insert(nameKey(group.name.back()));
        }
      for (const auto &table : cursorQuery->tables) {
        if (!table.definition || !table.definition->complete) return;
        if (groupedInputsOnly) continue;
        for (const auto &column : table.definition->columns) {
          stop();
          if (++inspected > options.maxCatalogEntries) {
            result.truncated = true;
            return;
          }
          inputNames.insert(nameKey(column.name));
        }
      }
    }
    const auto implicit = nativePg
        ? postgresExpressionLabels(*cursorQuery, options.language.postgresAtLeast(14), [&] { stop(); })
        : std::vector<std::string>{};
    const auto labelAt = [&](std::size_t index) -> const std::string & {
      const auto &alias = cursorQuery->projections[index].alias;
      return nativePg && alias.empty() ? implicit[index] : alias;
    };
    std::map<std::string, std::size_t> counts, firstTarget;
    for (std::size_t i = 0; i < cursorQuery->projections.size(); ++i) {
      stop();
      const auto &projection = cursorQuery->projections[i];
      if (projection.compositeFields) {
        for (const auto &field : projection.compositeFields->columns)
          ++counts[nameKey(field.name)];
      } else if (!labelAt(i).empty()) {
        const auto label = nameKey(labelAt(i));
        if (nativePg) {
          const auto [first, inserted] = firstTarget.try_emplace(label, i);
          if (!inserted && counts[label] == 1 && postgresSameTarget(*cursorQuery, first->second, i))
            continue;
        }
        ++counts[label];
      }
    }
    for (std::size_t index = 0; index < cursorQuery->projections.size(); ++index) {
      stop();
      const auto &projection = cursorQuery->projections[index];
      if (projection.compositeFields) {
        for (const auto &field : projection.compositeFields->columns) {
          stop();
          if (++inspected > options.maxCatalogEntries) {
            result.truncated = true;
            return;
          }
          const auto key = nameKey(field.name);
          if (counts[key] == 1 && !inputNames.count(key))
            add(field.name, spelling(field.name, quotedPrefix), "expanded output field", CompletionKind::Alias, 146);
        }
        continue;
      }
      const auto &label = labelAt(index);
      if (label.empty() && !oraclePositions) continue;
      if (nativePg && projection.alias.empty() && label == "?column?" && !quotedPrefix) continue;
      if (++inspected > options.maxCatalogEntries) { result.truncated = true; break; }
      if (expressionGrouping && !groupingAlias(projection.expression, grouping)) continue;
      if (oraclePositions) {
        const auto ordinal = std::to_string(index + 1);
        add(ordinal, ordinal, projection.alias.empty() ? "SELECT output position" :
            "SELECT output position · " + projection.alias, CompletionKind::Keyword, 139);
      }
      if (label.empty()) continue;
      const auto name = nameKey(label);
      if (counts.at(name) > 1 || inputNames.count(name) ||
          (nativePg && firstTarget.at(name) != index)) continue;
      const auto &expr = cursorQuery->expressions.at(projection.expression);
      // Grouping keys must resolve to an eligible scalar projection.
      if (grouping && !expressionGrouping &&
          (expr.kind != ExprKind::Name || !expr.binding || expr.binding->scope != cursorQuery->id))
        continue;
      add(label, spelling(label, quotedPrefix),
          std::string("SELECT 输出列 · ") + valueTypeName(expr.type), CompletionKind::Column, 145);
    }
  }
  std::optional<ProceduralSymbolId> mySqlTransitionQualifier() const {
    if (!routine.ast.mySqlTrigger || qualifier.size() != 1) return {};
    const auto row = fold(qualifier.front());
    if (row == "NEW") return routine.ast.mySqlTrigger->newRow;
    if (row == "OLD") return routine.ast.mySqlTrigger->oldRow;
    return {};
  }
  bool matchesTablePath(const ModelTable &table, const std::string &alias,
                        const std::vector<std::string> &parts, std::size_t count) const {
    const auto equal = [&](const std::string &a, const std::string &b) {
      return relationKey(a) == relationKey(b) || (catalog && catalog->relationNameEquals(a, b));
    };
    if (names.olapCatalogs && (count == 2 || count == 3)) {
      const auto path = detail::olapTablePath(table, &names);
      return !path.database.empty() && equal(parts[count - 1], alias) &&
             equal(parts[count - 2], std::string(path.database)) &&
             (count == 2 || (!path.catalog.empty() && equal(parts.front(), std::string(path.catalog))));
    }
    if (count == 2 && table.name.size() == 1 && equal(parts[1], alias)) {
      const auto owner = detail::baseTableOwner(dialect, options.language.extension, table);
      if (!owner.empty() && equal(parts.front(), std::string(owner))) return true;
    }
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None && count == 2 &&
        oracleSchemaQualifiedRelation(table, {parts[0], parts[1]})) return true;
    return table.alias.empty() && count == table.name.size() &&
           std::equal(parts.begin(), parts.begin() + count, table.name.begin(), equal);
  }
  void columns() {
    if (trinoRowCompletion) {
      if (parameterPrefix) return;
      if (!quotedPrefix && cursorQuery && (options.language.extension == SqlExtension::None ||
          options.language.extension == SqlExtension::PrestoSql) &&
          std::any_of(cursorQuery->projections.begin(), cursorQuery->projections.end(), [&](const auto &item) {
            const auto &projection = cursorQuery->expressions.at(item.expression);
            return projection.origin.begin <= cursor && cursor <= projection.origin.end;
          }))
        add("*", "*", "Expand all ROW fields", CompletionKind::Keyword, 158);
      const auto &row = *trinoRowCompletion;
      std::map<std::string, std::size_t> counts;
      for (const auto &name : row.names)
        if (!name.empty()) ++counts[asciiUpper(name)];
      for (std::size_t i = 0; i < row.names.size(); ++i) {
        const auto &name = row.names[i];
        if (!name.empty() && counts.at(asciiUpper(name)) == 1)
          add(name, spelling(name, quotedPrefix), std::string("Trino ROW field · ") + valueTypeName(valueCategory(row.fields.at(i))),
              CompletionKind::Column, 160);
      }
      return;
    }
    if (mySqlTransitionQualifier()) return;
    struct Column {
      std::string name;
      const VisibleRelation *source;
      ValueType type;
      bool qualifiedOnly;
      std::size_t depth;
      std::string comment;
      bool ambiguous = false;
    };
    std::vector<Column> columns;
    // Visible relations are visited from the current SELECT outwards.
    // Only siblings compete for a bare name. More distant rows can still
    // be addressed through their alias, never through a made-up qualifier.
    struct Nearest {
      std::size_t depth, count;
    };
    std::map<std::string, Nearest> nearest;
    std::set<std::pair<std::size_t, std::string>> incompleteSiblings;
    const auto observe = [&](const std::string &name, std::size_t depth) {
      auto &group = nearest.try_emplace(key(name), Nearest{depth, 0}).first->second;
      if (group.depth == depth) ++group.count;
    };
    std::set<std::string> locals;
    if (routineQueryContext && routineQueryContext->localPolicy != LocalNamePolicy::PreferColumns &&
        qualifier.empty())
      for (const auto &local : routineQueryContext->localSymbols())
        if (local.name.size() == 1) locals.insert(key(local.name.front()));
    using Site = SqlServerFullTextCompletion;
    const auto site = nameSite.sqlServerFullText;
    const bool mySqlFullText = nameSite.mySqlFullText == MySqlFullTextCompletion::Column;
    const bool fullTextColumn = mySqlFullText || site != Site::None;
    const bool property = site == Site::PropertyColumn;
    const auto matches = [&](const VisibleRelation &relation, const std::vector<std::string> &parts,
                             std::size_t count) {
      if (count == 1)
        return (dialect != Dialect::PostgreSQL || relation.owner.empty()) &&
               (relationKey(parts.front()) == relationKey(relation.alias) ||
                (catalog && catalog->relationNameEquals(parts.front(), relation.alias)));
      return matchesTablePath(relation.table, relation.alias, parts, count);
    };
    const auto &first = mySqlFullText ? nameSite.mySqlFullTextFirstColumn : nameSite.sqlServerFullTextFirstColumn;
    const VisibleRelation *preferred = nullptr;
    if ((site == Site::Column || mySqlFullText) && !first.empty()) {
      // Both CONTAINS and MATCH require the same table throughout a list.
      // The first column may be unqualified and beyond the candidate limit.
      const auto lookupLimit = std::max(options.maxCatalogEntries, options.language.limits.inferredColumns);
      std::size_t inspected = 0;
      for (const auto &relation : visible) {
        stop();
        if (first.size() > 1) {
          if (!matches(relation, first, first.size() - 1)) continue;
        } else {
          const auto table = definition(relation);
          if (!table || !table->complete) {
            preferred = nullptr;
            break;
          }
          bool found = false;
          for (const auto &column : table->columns) {
            if ((inspected & 127u) == 0) stop();
            if (++inspected > lookupLimit) {
              result.truncated = true;
              return;
            }
            if (key(column.name) == key(first.front())) {
              found = true;
              break;
            }
          }
          if (!found) continue;
        }
        if (preferred) {
          preferred = nullptr;
          break;
        }
        preferred = &relation;
      }
      // An unresolved qualifier or ambiguous first column must not widen
      // a full-text list to unrelated joined tables.
      if (!preferred && (first.size() > 1 || visible.size() > 1)) return;
    }
    ColumnBudget budget(*this);
    // A prefix can match the alias in "u.id". Count the other relations'
    // columns too, otherwise a shared id appears unique and loses its prefix.
    const bool includeAliases = qualifier.empty() && !budget.wanted.empty() &&
        std::any_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return fold(relation.alias).rfind(budget.wanted, 0) == 0 ||
                 (!relation.owner.empty() && fold(relation.owner).rfind(budget.wanted, 0) == 0);
        });
    for (const auto &relation : visible) {
      stop();
      if (!qualifier.empty() && !matches(relation, qualifier, qualifier.size())) continue;
      auto table = definition(relation);
      if (!relation.owner.empty() && (!table || !table->complete))
        incompleteSiblings.emplace(relation.depth, relationKey(relation.alias));
      if (relation.table.oracleFlashback && relation.table.oracleFlashback->versions) {
        for (const auto name : oracleVersionColumnNames()) {
          if (table && std::any_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                return column.name == name;
              })) continue;
          if (columns.size() >= options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          std::string spelling(name);
          observe(spelling, relation.depth);
          const auto type = oracleVersionColumnType(name);
          columns.push_back({std::move(spelling), &relation, type ? valueCategory(*type) : ValueType::Unknown, false, relation.depth, {}});
        }
      }
      if (!table)
        continue;
      const bool qualifiedOnly = relation.table.rowVersion ||
          (relation.table.pseudo && relation.alias == "excluded" &&
           (dialect == Dialect::SQLite || dialect == Dialect::PostgreSQL));
      // PostgreSQL permits duplicate output labels. Qualifying such a
      // label by this same relation still leaves an ambiguous reference.
      const bool checkLabels = dialect == Dialect::PostgreSQL &&
          (relation.table.query || !relation.table.columnAliases.empty());
      std::map<std::string_view, std::size_t> positions;
      for (const auto &col : table->columns) {
        if (!budget.visit()) break;
        if (!budget.accept(col.name, includeAliases)) {
          if (checkLabels) {
            const auto duplicate = positions.find(col.name);
            if (duplicate != positions.end()) columns[duplicate->second].ambiguous = true;
          }
          continue;
        }
        if (!qualifiedOnly) observe(col.name, relation.depth);
        if (expect == Expect::JoinedUpdateColumn && col.mysqlGenerated != MySqlGeneratedStorage::Ordinary &&
            prefix.empty()) continue;
        if (nameSite.mySqlMember == MySqlMemberCompletion::Document &&
            (col.type == ValueType::Integer || col.type == ValueType::Decimal || col.type == ValueType::Boolean))
          continue;
        if (fullTextColumn && ((preferred && preferred != &relation) ||
              !(mySqlFullText ? possibleMySqlFullTextColumn(col.type, col.sqlType.get())
                              : possibleSqlServerFullTextColumn(col.type, col.sqlType.get()))))
          continue;
        if (checkLabels) {
          const auto [first, fresh] = positions.emplace(col.name, columns.size());
          if (!fresh) {
            columns[first->second].ambiguous = true;
            continue;
          }
        }
        columns.push_back({col.name, &relation, col.type, qualifiedOnly, relation.depth, col.comment});
      }
    }
    const bool sqliteSharedSource = dialect == Dialect::SQLite && qualifier.size() == 1 &&
        !visible.empty() && visible.front().depth == 0 && !visible.front().owner.empty() &&
        std::all_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return relation.depth || key(relation.alias) == key(qualifier.front());
        });
    if (!fullTextColumn && (qualifier.empty() || sqliteSharedSource) && !result.truncated &&
        nameSite.mySqlMember == MySqlMemberCompletion::None)
      mergedJoinColumns(locals);
    for (const auto &col : columns) {
      if (col.ambiguous || col.name.empty()) continue;
      const auto slot = key(col.name);
      const auto group = nearest.find(slot);
      const bool outer = group != nearest.end() && group->second.depth != col.depth;
      const bool shadowed = outer || (group != nearest.end() && group->second.count > 1);
      const auto &relation = *col.source;
      if (expect == Expect::JoinedUpdateColumn &&
          (relation.depth || relation.table.query || relation.table.pseudo ||
           assignedJoinColumns.count({relation.table.sourceNameOrigin.begin, slot}))) continue;
      // A missing sibling snapshot cannot prove that a short name is unique.
      const bool incomplete = !relation.owner.empty() && incompleteSiblings.count({relation.depth, relationKey(relation.alias)});
      if (outer && !qualifier.empty()) continue;
      if (qualifier.size() == 1 && !relation.owner.empty() && (shadowed || budget.truncated || incomplete)) continue;
      const bool required = col.qualifiedOnly || sqlServerOutput || shadowed || incomplete ||
          (((fullTextColumn && result.truncated) || budget.truncated) && visible.size() > 1) || locals.count(slot);
      // The display alias can fall back to a table name. Only the bound
      // table knows whether the query actually declared an alias.
      const bool preferAlias = options.qualifyColumnsWithAlias && expressionSlot && !fullTextColumn &&
          cursorQuery && cursorQuery->kind == StatementKind::Select && !cursorQuery->mySqlQueryGroup &&
          !relation.table.alias.empty() && !relation.table.inferredFunctionAlias && !relation.table.pseudo;
      const bool qualified = qualifier.empty() && (required || preferAlias);
      if (qualified && (property || relation.alias.empty())) continue;
      const auto name = spelling(col.name, quotedPrefix);
      const auto sourceName = (relation.catalogOwner.empty() ? "" : relation.catalogOwner + ".") +
          (relation.owner.empty() ? relation.alias : relation.owner + "." + relation.alias);
      const auto label = qualified ? sourceName + "." + col.name : col.name;
      const auto insert = qualified ? relationPrefix(relation) + spelling(relation.alias) + "." + name : name;
      add(label, insert, (sourceName.empty() ? "derived column" : sourceName) + " · " + valueTypeName(col.type),
          CompletionKind::Column, 130, std::string::npos, 0, {std::size_t(-1), std::size_t(-1)},
          qualified && !required ? std::string_view(col.name) : std::string_view{}, col.comment);
    }
    if (qualifier.empty() && !property) relationAliases(preferred, fullTextColumn);
  }
  std::string relationPrefix(const VisibleRelation &relation, bool quoted = false) const {
    if (relation.owner.empty()) return {};
    if (relation.catalogOwner.empty()) return spelling(relation.owner, quoted) + ".";
    return spelling(relation.catalogOwner, quoted) + "." + spelling(relation.owner) + ".";
  }
  void relationAliases(const VisibleRelation *preferred, bool fullTextColumn) {
    for (const auto &relation : visible) {
      if (relation.alias.empty() || (preferred && preferred != &relation)) continue;
      if (expect == Expect::JoinedUpdateColumn) {
        if (!relation.depth && !relation.table.query && !relation.table.pseudo) {
          const auto owner = relationPrefix(relation);
          add(owner + relation.alias, owner + spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
              "update target", CompletionKind::Alias, 115);
        }
        continue;
      }
      if (!relation.owner.empty())
        add((relation.catalogOwner.empty() ? "" : relation.catalogOwner + ".") + relation.owner + "." + relation.alias,
            relationPrefix(relation, quotedPrefix) + spelling(relation.alias),
            "qualified table", CompletionKind::Alias, 115);
      else if (fullTextColumn)
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
            "full-text source alias", CompletionKind::Alias, 105);
      else if (sqlServerOutput)
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(), "OUTPUT row", CompletionKind::Alias, 145);
      else if (relation.table.rowVersion)
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
            *relation.table.rowVersion == DmlRowVersion::Old ? "previous row" : "current row", CompletionKind::Alias, 145);
      else if (relation.table.pseudo && relation.alias == "excluded" &&
               (dialect == Dialect::SQLite || dialect == Dialect::PostgreSQL))
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
            "proposed UPSERT row", CompletionKind::Alias, 145);
      else if (!relation.table.pseudo || relation.incomingRow)
        add(relation.alias, spelling(relation.alias, quotedPrefix),
            "query alias", CompletionKind::Alias, 115);
    }
  }
  // The call already exists to the right of the caret. Only replace the
  // namespace, never the separator, member or argument list.
  struct CallQualifier {
    bool procedure;
    std::optional<std::string> middle; // Oracle package or SQL Server schema (possibly omitted).
    std::string member;
  };
  std::optional<CallQualifier> callQualifier() const {
    if (!followingDot || parameterPrefix || !catalog || oracleCollectionIndexSite) return {};
    const bool tsql = dialect == Dialect::SQLServer;
    if (dialect == Dialect::Oracle || tsql) {
      if (qualifier.size() > 1) return {};
    } else if (!qualifier.empty() || (dialect != Dialect::PostgreSQL && !mysqlDatabaseQualifier())) return {};
    const bool procedure = expect == Expect::Procedure ||
                           (expect == Expect::Statement && routineSite.oracleProcedureName);
    const bool module = tsql && expect == Expect::ExecuteModule;
    if (!procedure && !module && expect != Expect::Expression) return {};
    auto next = nextCompletionToken();
    if (next == tokens.end() || !isSymbol(*next, ".")) return {};
    advanceCompletionToken(next);
    if (next == tokens.end()) return {};
    std::string member;
    if (ident(*next)) {
      member = canonical(*next);
      advanceCompletionToken(next);
    } else if (!module || !isSymbol(*next, ".")) return {};
    std::optional<std::string> middle;
    if (next != tokens.end() && isSymbol(*next, ".")) {
      if ((!tsql && dialect != Dialect::Oracle) || !qualifier.empty()) return {};
      middle = std::move(member);
      advanceCompletionToken(next);
      if (next == tokens.end() || !ident(*next)) return {};
      member = canonical(*next);
      advanceCompletionToken(next);
    }
    if (!module && (next == tokens.end() || !(isSymbol(*next, "(") || (procedure && isSymbol(*next, ";")))))
      return {};
    return CallQualifier{procedure, std::move(middle), std::move(member)};
  }
  void callQualifiers(const CallQualifier &site) {
    // Use the known database list without walking every sibling catalog.
    if (mysqlDatabaseQualifier() || (dialect == Dialect::SQLServer && site.middle)) {
      relationQualifiers();
      return;
    }
    auto lookup = names;
    if (dialect == Dialect::SQLServer && !qualifier.empty()) lookup.database = qualifier.front();
    // EXEC accepts both procedures and scalar functions.
    if (expect == Expect::ExecuteModule) routineOwners(lookup, site, true);
    if (site.procedure && options.language.extension == SqlExtension::Dameng) routineOwners(lookup, site, false);
    routineOwners(lookup, site, site.procedure);
  }
  void routineOwners(const NameResolutionContext &lookup, const CallQualifier &site, bool procedure) {
    const auto package = site.middle.value_or("");
    const auto &member = site.member;
    const auto wanted = fold(prefix);
    std::set<std::pair<std::string, std::string>> seen;
    const auto matches = [&](const auto &database, const auto &schema, const auto &pkg, const auto &name) {
      stop();
      const bool exact = dialect == Dialect::SQLServer && options.language.sqlServerCaseSensitiveIdentifiers.value_or(false);
      if (database != lookup.database || (exact ? name != member : key(name) != key(member)) ||
          (dialect != Dialect::Oracle && !pkg.empty())) return false;
      if (!package.empty() || pkg.empty())
        return (dialect == Dialect::SQLServer || qualifier.empty()) && !schema.empty() && key(pkg) == key(package) &&
               nameMatch(schema, wanted, true) && seen.emplace(schema, pkg).second;
      return (qualifier.empty() || key(schema) == key(qualifier.front())) &&
             nameMatch(pkg, wanted, true) && seen.emplace(schema, pkg).second;
    };
    const auto routines = catalog->matchingRoutines(lookup, procedure, options.maxCatalogEntries + 1, matches);
    result.truncated |= routines.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(routines.size(), options.maxCatalogEntries); ++i) {
      const auto &r = routines[i];
      if (options.language.extension == SqlExtension::Dameng && site.procedure && !procedure &&
          !damengModuleFunction(r)) continue;
      if (dialect == Dialect::SQLServer && !procedure &&
          (r.kind == RoutineKind::TableFunction ||
           (expect == Expect::ExecuteModule && r.kind != RoutineKind::Scalar && r.kind != RoutineKind::Unknown)))
        continue;
      if (!package.empty() || r.packageName.empty()) {
        add(r.schema, spelling(r.schema, quotedPrefix), "routine owner", CompletionKind::Schema, 125);
      } else {
        const bool remote = qualifier.empty() && !r.schema.empty() && key(r.schema) != key(names.schema);
        auto label = remote ? r.schema + "." + r.packageName : r.packageName;
        auto text = (remote ? spelling(r.schema) + "." : "") + spelling(r.packageName, quotedPrefix);
        add(label, text, "Oracle package", CompletionKind::Package, remote ? 115 : 125,
            std::string::npos, 0, result.replacement, r.packageName);
      }
    }
  }
  // Completing the first part of "s|.id" must not insert "s.id.id".
  // Keep the normal expression path when the prefix matches no visible source.
  bool completeExpressionQualifier() {
    if (!followingDot || !qualifier.empty() || parameterPrefix || expect != Expect::Expression ||
        visible.empty() || oracleCollectionIndexSite || trinoRowCompletion ||
        nameSite.sqlServerFullText != SqlServerFullTextCompletion::None ||
        nameSite.mySqlFullText != MySqlFullTextCompletion::None)
      return false;
    // Do not preempt a package call or a multi-part owner path.
    auto next = nextCompletionToken();
    if (next == tokens.end() || !isSymbol(*next, ".")) return false;
    advanceCompletionToken(next);
    if (next != tokens.end() && ident(*next)) {
      advanceCompletionToken(next);
      if (next != tokens.end() && (isSymbol(*next, ".") || isSymbol(*next, "("))) return false;
    }
    const auto count = dedup.size();
    relationAliases(nullptr, false);
    return dedup.size() > count;
  }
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
  void oracleLocalTypeNames() {
    std::set<std::string> shadowed;
    for (auto scope = visibleRoutineScope(); scope; scope = routine.ast.scopes[scope].parent) {
      const auto &block = routine.ast.scopes[scope];
      if (!qualifier.empty() && (qualifier.size() != 1 || key(block.label) != key(qualifier.front())))
        continue;
      for (auto id : block.oracleRefCursorTypes) {
        stop();
        const auto &type = routine.ast.oracleRefCursorTypes[id];
        if (type.origin.end > result.replacement.begin || !shadowed.insert(key(type.name)).second)
          continue;
        if (!routineSite.oracleRefCursorReturn)
          add(type.name, spelling(type.name, quotedPrefix),
              type.result ? "PL/SQL strong REF CURSOR type" : "PL/SQL weak REF CURSOR type",
              CompletionKind::Type, 151);
      }
      for (auto id : block.oracleRecordTypes) {
        stop();
        const auto &type = routine.ast.oracleRecordTypes[id];
        if (type.origin.end > result.replacement.begin || !shadowed.insert(key(type.name)).second)
          continue;
        add(type.name, spelling(type.name, quotedPrefix), "PL/SQL record type", CompletionKind::Type, 151);
      }
      for (auto id : block.oracleCollectionTypes) {
        stop();
        const auto &type = routine.ast.oracleCollectionTypes.at(id);
        if (type.origin.end > result.replacement.begin || !shadowed.insert(key(type.name)).second)
          continue;
        if (!routineSite.oracleRefCursorReturn)
          add(type.name, spelling(type.name, quotedPrefix), "PL/SQL collection type", CompletionKind::Type, 151);
      }
      for (auto id : block.symbols) {
        stop();
        const auto &symbol = routine.ast.symbols[id];
        if (routineSymbolVisible(symbol, cursor)) shadowed.insert(key(symbol.name));
      }
      for (auto id : block.cursors) {
        stop();
        const auto &cursor = routine.ast.cursors[id];
        if (cursor.origin.end <= result.replacement.begin) shadowed.insert(key(cursor.name));
      }
      if (!qualifier.empty()) break;
    }
  }
  void cursorNames(bool includeOracleVariables = false, bool includeImplicitFirebird = false,
                   bool requireStrongOracle = false, bool includeNamed = true) {
    const bool qualified = dialect == Dialect::Oracle && !qualifier.empty();
    std::set<std::string> shadowed;
    for (auto scope = visibleRoutineScope(); scope; scope = routine.ast.scopes[scope].parent) {
      if (qualified && (qualifier.size() != 1 ||
          key(routine.ast.scopes[scope].label) != key(qualifier.front())))
        continue;
      for (auto id : routine.ast.scopes[scope].cursors) {
        stop();
        const auto &cursor = routine.ast.cursors[id];
        if ((cursor.firebirdImplicit && !includeImplicitFirebird) ||
            cursor.origin.end > result.replacement.begin ||
            !shadowed.insert(key(cursor.name)).second)
          continue;
        if (!includeNamed) continue;
        const auto reserved = [&](const std::string &name) {
          static const std::set<std::string> directions = {"NEXT", "PRIOR", "FIRST", "LAST",
              "ABSOLUTE", "RELATIVE", "FORWARD", "BACKWARD", "ALL", "FROM", "IN"};
          return dialect == Dialect::PostgreSQL && directions.count(fold(name));
        };
        add(cursor.name, spelling(cursor.name, quotedPrefix || reserved(cursor.name) || fold(cursor.name) == "NEXT"),
            "routine cursor", CompletionKind::Cursor, 140);
      }
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle)
        for (auto id : routine.ast.scopes[scope].symbols) {
          stop();
          const auto &symbol = routine.ast.symbols[id];
          if (!routineSymbolVisible(symbol, cursor) || !shadowed.insert(key(symbol.name)).second) continue;
          if (includeOracleVariables && dialect == Dialect::Oracle && oracleRefcursor(symbol) &&
              ((!routineSite.oracleRefCursorReturn && !requireStrongOracle) || (symbol.oracleRefCursorType &&
                  routine.ast.oracleRefCursorTypes[symbol.oracleRefCursorType].result)))
            add(symbol.name, spelling(symbol.name, quotedPrefix), "Oracle cursor variable",
                CompletionKind::Cursor, 144);
        }
      if (qualified) break;
    }
  }
  void routineRecordFields(ProceduralScopeId scope) {
    if (const auto row = mySqlTransitionQualifier()) {
      if (!*row) return;
      const auto &symbol = routine.ast.symbols.at(*row);
      const bool write = routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement;
      if (write && !routineSymbolWritable({dialect, options.language.extension}, symbol)) return;
      if (const auto record = proceduralRecordType(routine, scope, *row)) {
        result.truncated |= record->columns.size() > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(record->columns.size(), options.maxCatalogEntries); ++i) {
          stop();
          const auto &field = record->columns[i];
          add(field.name, spelling(field.name, quotedPrefix), "trigger row · " + fold(symbol.name),
              CompletionKind::Column, 160);
        }
      }
      return;
    }
    const bool postgresTarget = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresUserTypes) &&
        (routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement);
    if ((routine.records.empty() && routine.queryLoopRecords.empty()) ||
        qualifier.empty() || (dialect != Dialect::Oracle && !postgresTarget && qualifier.size() > 2))
      return;
    if (!oracleCollectionIndexSite && qualifier.size() == 1 && expect == Expect::Expression &&
        std::any_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return relation.alias == qualifier.front();
        }))
      return;
    for (auto id = scope; id; id = routine.ast.scopes[id].parent) {
      for (auto symbolId : routine.ast.scopes[id].symbols) {
        stop();
        const auto &symbol = routine.ast.symbols[symbolId];
        if (!routineSymbolVisible(symbol, cursor)) continue;
        const bool labeled = qualifier.size() >= 2 && symbol.name == qualifier[1] &&
            routineSymbolLabel(routine.ast, symbol) == qualifier.front();
        const bool damengRow = routine.ast.damengTrigger && symbol.kind == SymbolKind::Implicit &&
            !symbol.name.empty() && symbol.name.front() == ':';
        const bool sameName = dialect == Dialect::MariaDB ? fold(symbol.name) == fold(qualifier.front()) :
            symbol.name == qualifier.front() || (damengRow && routineSite.damengTriggerCondition &&
                (symbol.name == ":OLD" || symbol.name == ":NEW") &&
                std::string_view(symbol.name).substr(1) == qualifier.front());
        const std::size_t base = labeled ? 2 : sameName ? 1 : 0;
        if (!base || (base < qualifier.size() && dialect != Dialect::Oracle && !postgresTarget)) continue;
        if ((expect == Expect::VariableTarget || expect == Expect::Statement) &&
            !routineSymbolWritable({dialect, options.language.extension}, symbol)) return;
        auto record = proceduralRecordType(routine, scope, symbolId);
        if (record && base < qualifier.size())
          record = findProceduralRecordField(std::move(record), qualifier.begin() + base, qualifier.end()).nested;
        if (!record) return;
        const auto detail = (damengRow || isPostgresTriggerRow(routine.ast, symbol) ? "trigger row · " : "record · ") +
            symbol.name;
        std::size_t count = 0;
        for (const auto &field : record->columns) {
          stop();
          if (++count > options.maxCatalogEntries) { result.truncated = true; break; }
          if (routineSite.oracleBulkDestination && field.type != ValueType::Unknown)
            continue;
          add(field.name, spelling(field.name, quotedPrefix), detail, CompletionKind::Column, 150);
        }
        return;
      }
    }
  }
  bool mySqlSessionVariableSite() const {
    if (options.language.extension == SqlExtension::ClickHouse) return false;
    if (prefix.empty()) return nameSite.mySqlSelectIntoTarget;
    if (prefix.front() != '@' || quotedPrefix || source.compare(result.replacement.begin, 2, "@@") == 0)
      return false;
    // A bare @ after an account is still a symbol while its host is
    // missing. Do not turn the account separator into a variable.
    if (prefix == "@" && !before.empty()) {
      const auto last = before.size() - 1;
      if (before.back().kind == TokenKind::String || before.back().kind == TokenKind::Identifier ||
          (last && (wordAt(before, last - 1, "USER") || wordAt(before, last - 1, "ROLE"))) ||
          wordAt(before, 0, "GRANT") || wordAt(before, 0, "REVOKE")) return false;
    }
    return true;
  }
  std::string sqlServerVariableSpelling(SourceRange origin, const std::string &canonicalName) const {
    // Routine symbols use a folded key for lookup. Recover the declaration
    // token for display, without picking up references from its initializer.
    auto it = std::lower_bound(tokens.begin(), tokens.end(), origin.begin,
        [](const Token &t, std::size_t offset) { return t.range.begin < offset; });
    if (it != tokens.end() && wordAt(tokens, std::size_t(it - tokens.begin()), "DECLARE")) ++it;
    while (it != tokens.end() && it->kind == TokenKind::Comment) ++it;
    if (it != tokens.end() && it->kind == TokenKind::Parameter && it->range.end <= origin.end &&
        it->range.end <= source.size()) {
      auto raw = source.substr(it->range.begin, it->range.end - it->range.begin);
      if (fold(raw) == fold(canonicalName)) return raw;
    }
    return canonicalName;
  }
  void variables(bool cursorOnly = false) {
    if (nameSite.oracleReturningColumn) return;
    if (!cursorOnly && qualifier.empty() && expect == Expect::Expression)
      for (const auto &parameter : nameSite.duckDbMacroParameters) {
        stop();
        add(parameter, spelling(parameter, quotedPrefix), "DuckDB macro parameter",
            CompletionKind::RoutineParameter, 155);
      }
    if (!cursorOnly && dialect == Dialect::SQLServer && !routineHeader && qualifier.empty() &&
        !quotedPrefix) {
      const auto &locals = cursorQuery ? cursorQuery->context.sqlServerScalars : names.sqlServerScalars;
      if (locals)
        for (const auto &entry : *locals) {
          stop();
          const auto &name = entry.variable.name;
          add(name, name, "scalar variable declared in this batch", CompletionKind::Variable, 150);
        }
    }
    if (!cursorOnly && declarations && mysql(dialect) && qualifier.empty() && mySqlSessionVariableSite()) {
      for (const auto &spelling : declarations->mysqlUserVariables(options.maxCatalogEntries)) {
        const auto name = "@" + mySqlUserVariableName(spelling);
        add(spelling, spelling, "MySQL session variable declared in this script", CompletionKind::Variable, 150,
            std::string::npos, 0, result.replacement, name);
      }
    }
    if (!cursorOnly && qualifier.empty())
      for (const auto &parameter : embeddedSqlParameters) {
        stop();
        if (parameter.readOnly) continue;
        add(parameter.name, parameter.name, "dynamic SQL parameter · " + parameter.typeName,
            CompletionKind::Variable, 150, std::string::npos, 0, {std::size_t(-1), std::size_t(-1)},
            std::string_view(parameter.name).substr(1));
      }
    const auto scope = visibleRoutineScope();
    if (!cursorOnly) routineRecordFields(scope);
    std::set<std::string> shadowed;
    std::set<std::string> relationColumns, relationAliases;
    std::size_t inspected = 0;
    if (!oracleCollectionIndexSite && dialect != Dialect::Firebird && routineQueryContext &&
        routineQueryContext->localPolicy != LocalNamePolicy::PreferLocals &&
        qualifier.empty() && expect == Expect::Expression)
      for (const auto &relation : visible) {
        stop();
        relationAliases.insert(key(relation.alias));
        if (auto table = definition(relation))
          for (const auto &column : table->columns) {
            if ((inspected++ & 127u) == 0) stop();
            relationColumns.insert(key(column.name));
          }
      }
    const bool positional = dialect == Dialect::PostgreSQL && !prefix.empty() && prefix.front() == '$';
    std::vector<std::size_t> ordinals;
    if (positional) {
      ordinals.resize(routine.ast.symbols.size());
      forEachPostgresParameter(routine.ast, [&](std::size_t ordinal, ProceduralSymbolId id) {
        ordinals[id] = ordinal;
      });
    }
    for (auto id = scope; id; id = routine.ast.scopes[id].parent) {
      const auto &s = routine.ast.scopes[id];
      for (auto symbolId : s.symbols) {
        if ((inspected++ & 127u) == 0) stop();
        const auto &symbol = routine.ast.symbols[symbolId];
        if (isMySqlTriggerRow(routine.ast, symbolId)) {
          const bool write = routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement;
          if (!cursorOnly && qualifier.empty() && !parameterPrefix && !quotedPrefix &&
              (!write || routineSymbolWritable({dialect, options.language.extension}, symbol))) {
            const auto row = fold(symbol.name);
            add(row, row + qualifierSuffix(), "trigger row", CompletionKind::Alias, 150);
          }
          continue;
        }
        if (!qualifier.empty() && (qualifier.size() != 1 ||
            key(routineSymbolLabel(routine.ast, symbol)) != key(qualifier.back())))
          continue;
        if (!sqlRoutineSymbolVisible(routine.ast, symbol) ||
            !routineSymbolVisible(symbol, cursor))
          continue;
        auto label = symbol.name;
        if (label.empty() && !positional) continue;
        if (dialect == Dialect::SQLServer && !label.empty())
          label = sqlServerVariableSpelling(symbol.origin, "@" + label).substr(1);
        const bool damengRow = routine.ast.damengTrigger && symbol.kind == SymbolKind::Implicit &&
            !label.empty() && label.front() == ':';
        if (damengRow && !qualifier.empty()) continue;
        if (damengRow && routineSite.damengTriggerCondition && !parameterPrefix) label.erase(0, 1);
        if (routine.ast.damengTrigger && parameterPrefix && !damengRow) continue;
        if (positional) {
          const auto ordinal = ordinals[symbolId];
          if (!ordinal || !qualifier.empty()) continue;
          label = "$" + std::to_string(ordinal);
        }
        if (!shadowed.insert(key(label)).second)
          continue;
        if (nameSite.oracleIteratorCursors && oracleRefcursor(symbol))
          continue;
        if (symbol.id == routineSite.unreadableIterationIndex)
          continue;
        if ((routineSite.oracleForallCollection || routineSite.oracleBulkDestination) &&
            !symbol.oracleCollectionType && !symbol.record &&
            typeCategory(symbol.type.name, dialect) != ValueType::Unknown)
          continue;
        if (routineSite.oracleRefCursorReturn && !symbol.record)
          continue;
        if (cursorOnly && (dialect == Dialect::PostgreSQL ? !postgresRefcursor(symbol)
            : symbol.type.name.size() != 1 || fold(symbol.type.name.front()) != "CURSOR"))
          continue;
        if ((expect == Expect::VariableTarget || expect == Expect::Statement) &&
            !routineSymbolWritable({dialect, options.language.extension}, symbol))
          continue;
        const bool bareRow = damengRow && routineSite.damengTriggerCondition && !parameterPrefix &&
            (symbol.name == ":OLD" || symbol.name == ":NEW");
        auto text = damengRow ? (bareRow ? label : symbol.name) + qualifierSuffix() : dialect == Dialect::SQLServer
                              ? "@" + label
                              : positional ? label : spelling(label, quotedPrefix);
        if (routine.ast.firebirdModule && routineQueryContext && expect == Expect::Expression &&
            routineQueryContext->environment == SemanticEnvironment::Sql &&
            (before.empty() || !isSymbol(before.back(), ":"))) text.insert(text.begin(), ':');
        if (!positional && relationColumns.count(key(label))) {
          const auto &scopeLabel = routineSymbolLabel(routine.ast, symbol);
          if (scopeLabel.empty() || relationAliases.count(key(scopeLabel))) continue;
          text = spelling(scopeLabel) + "." + text;
        }
        std::string detail = symbol.kind == SymbolKind::Parameter
                ? positional && !symbol.name.empty() ? "routine parameter · " + symbol.name : "routine parameter"
                : symbol.kind == SymbolKind::OutputParameter ? "result column variable"
                : dialect == Dialect::Firebird && symbol.typeCursor ? "Firebird cursor row"
                : damengRow || isPostgresTriggerRow(routine.ast, symbol) ? "trigger row"
                : symbol.kind == SymbolKind::Implicit ? "PL/pgSQL implicit variable"
                : symbol.kind == SymbolKind::LoopRecord ? "cursor loop record"
                : symbol.kind == SymbolKind::LoopIndex
                    ? symbol.oracleIterandMutable.value_or(false) ? "mutable FOR iterand" : "FOR iterand"
                : symbol.kind == SymbolKind::ExceptionStatus ? "PL/pgSQL exception status"
                : "local variable";
        if (symbol.type.anchor != TypeAnchor::None) {
          const bool row = symbol.type.anchor == TypeAnchor::RowType;
          detail += dialect == Dialect::MariaDB ? (row ? " · ROW TYPE OF" : " · TYPE OF") :
                                                 (row ? " · %ROWTYPE" : " · %TYPE");
        }
        else if (const auto type = generateTypeSql(symbol.type, dialect); type.ok() && !type.sql.empty())
          detail += " · " + type.sql;
        if (expect == Expect::Statement && mysql(dialect)) {
          text = "SET " + text + " = ";
          detail += " · SET";
        }
        // Parameter matching removes one @. Pass the full spelling so a
        // second @ in a user declaration remains part of the filter.
        add(std::move(label), text, std::move(detail), CompletionKind::Variable, 140,
            std::string::npos, 0, result.replacement,
            dialect == Dialect::SQLServer && parameterPrefix ? std::string_view(text) : std::string_view{});
      }
    }
    if (scope && !cursorOnly && routine.ast.mySqlTrigger && expect == Expect::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix &&
        featureStatus(dialect, options.language, SqlFeature::MariaDbTriggerEvents) == FeatureStatus::Available) {
      const auto events = routine.ast.mySqlTrigger->header.eventMask();
      for (const auto event : {TriggerEvent::Insert, TriggerEvent::Update, TriggerEvent::Delete}) {
        const std::string word(mariaDbTriggerPredicateName(event));
        if ((events & triggerEventBit(event)) && !shadowed.count(key(word)))
          add(word, word, "trigger event predicate", CompletionKind::Keyword, 153);
      }
    }
  }
  bool sqlServerSchemaGap() const {
    return dialect == Dialect::SQLServer && qualifier.size() == 2 && qualifier.back().empty();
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
  bool catalogQualifierMatches(const std::string &database,const std::string &schema) const {
    if (qualifier.empty()) return true;
    if (nameSite.sqlServerSchemaBoundView && qualifier.size() > 1) return false;
    if (sqlServerSchemaGap()) {
      if ((expect != Expect::Relation && expect != Expect::ExecuteModule && expect != Expect::Expression) ||
          key(qualifier.front()) != key(database) || schema.empty()) return false;
      return key(database) != key(names.database) || names.schema.empty() || key(schema) == key(names.schema);
    }
    if (names.olapCatalogs && qualifier.size() == 2)
      return relationKey(qualifier.front()) == relationKey(database) &&
             relationKey(qualifier.back()) == relationKey(schema);
    if ((dialect == Dialect::SQLServer || dialect == Dialect::Trino) && qualifier.size() == 2)
      return key(qualifier.front()) == key(database) && key(qualifier.back()) == key(schema);
    if (dialect == Dialect::Trino && nameSite.kind == NameCompletionKind::Schema)
      return qualifier.size() == 1 && key(qualifier.front()) == key(database);
    return qualifier.size() == 1 && relationKey(qualifier.front()) == relationKey(mysqlDatabaseQualifier() ? database : schema);
  }
  NameResolutionContext qualifiedCatalogContext() const {
    auto lookup = names;
    if (names.olapCatalogs && qualifier.size() == 2) {
      lookup.database = qualifier.front();
      lookup.schema = qualifier.back();
      lookup.separateMySqlSchema = true;
      return lookup;
    }
    if (nameSite.informixDatabase) lookup.database = *nameSite.informixDatabase;
    if ((mysqlDatabaseQualifier() && qualifier.size() == 1) ||
        ((dialect == Dialect::SQLServer || dialect == Dialect::Trino) && qualifier.size() == 2) ||
        (dialect == Dialect::Trino && nameSite.kind == NameCompletionKind::Schema && qualifier.size() == 1))
      lookup.database = qualifier.front();
    return lookup;
  }
  bool qualifiesCatalogName(const std::string &schema) const {
    return qualifier.empty() && !schema.empty() && !mysqlDatabaseQualifier() &&
        (key(schema) != key(names.schema) || nameSite.sqlServerSchemaBoundView ||
         (dialect == Dialect::PostgreSQL && !quotedPrefix && prefix.find('.') != std::string::npos));
  }
  std::string catalogLabel(const std::string &schema,const std::string &name) const {
    return qualifiesCatalogName(schema)?schema+"."+name:name;
  }
  bool tempDbTable(const std::string &database, const std::string &table, ObjectKind kind) const {
    return dialect == Dialect::SQLServer && kind == ObjectKind::Table &&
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
                                                std::set<std::string> &schemas) {
    const auto wanted = fold(prefix);
    auto lookup = qualifiedCatalogContext();
    if (dialect == Dialect::SQLServer && !qualifier.empty() &&
        (key(qualifier.back()) == "DBO" ||
         (qualifier.size() == 2 && qualifier.back().empty() && lookup.schema.empty() &&
          key(qualifier.front()) == "TEMPDB")))
      lookup.schema = "dbo";
    const auto accepts = [&](const std::string &database, const std::string &schema, ObjectKind kind) {
      if (privilegeRelation && kind != ObjectKind::Table && kind != ObjectKind::View &&
          ((dialect != Dialect::PostgreSQL && dialect != Dialect::Oracle) || kind != ObjectKind::MaterializedView))
        return false;
      if (nameSite.kind == NameCompletionKind::LockRelation &&
          dialect == Dialect::PostgreSQL && kind == ObjectKind::MaterializedView) return false;
      if (nameSite.kind == NameCompletionKind::LockRelation &&
          dialect == Dialect::Db2 && (kind != ObjectKind::Table || schema == "SYSIBM")) return false;
      if (nameSite.kind == NameCompletionKind::SqlServerAlterIndexRelation &&
          kind != ObjectKind::Table && kind != ObjectKind::View) return false;
      return (!required || kind == *required) && catalogQualifierMatches(database, schema);
    };
    const auto match = [&](const std::string &database, const std::string &schema,
                           const std::string &table, ObjectKind kind) {
      stop();
      if (!accepts(database, schema, kind) || physicalTempName(database, table, kind)) return false;
      if (qualifier.empty() && !schema.empty() && fold(schema).rfind(wanted,0)==0) schemas.insert(schema);
      return nameMatch(catalogLabel(schema,table),wanted,true).has_value();
    };
    const bool tempDatabase = dialect == Dialect::SQLServer && key(lookup.database) == "TEMPDB";
    auto listing = !tempDatabase && prefix.empty() && qualifier.empty() && !required && !privilegeRelation &&
                   nameSite.kind != NameCompletionKind::LockRelation &&
                   nameSite.kind != NameCompletionKind::SqlServerAlterIndexRelation
        ? catalog->listRelations(lookup,options.maxCatalogEntries+1)
        : catalog->matchingRelations(lookup,options.maxCatalogEntries+1,match);
    if (listing.size() > options.maxCatalogEntries) {
      listing.resize(options.maxCatalogEntries);
      result.truncated = true;
      if (!wanted.empty()) {
        DirectMatchBudget budget{options.maxItems, options.maxItems};
        // Keep one exact and one prefix match in the binding's case
        // even when case-only siblings have already filled both quotas.
        const auto &preferred = caseSensitiveRelations ? prefix : bindingPrefix;
        DirectMatchBudget spelling{1, 1};
        auto direct = catalog->matchingRelations(lookup, 2 * options.maxItems + (preferred.empty() ? 0 : 2),
            [&](const std::string &database, const std::string &schema, const std::string &table, ObjectKind kind) {
              stop();
              if (!accepts(database, schema, kind) || physicalTempName(database, table, kind)) return false;
              const auto score = nameMatch(catalogLabel(schema, table), wanted, false);
              if (budget.accept(score)) return true;
              return !preferred.empty() && table.rfind(preferred, 0) == 0 && spelling.accept(score);
            });
        listing.insert(listing.end(), std::make_move_iterator(direct.begin()),
                                      std::make_move_iterator(direct.end()));
      }
    }
    return listing;
  }
  std::vector<std::string> namespaceNames(const NameResolutionContext &lookup, CatalogObjectKind kind,
                                          std::string_view alreadyOffered = {}) {
    if (!catalog) return {};
    const auto wanted = fold(prefix);
    auto list = catalog->matchingNamespaces(lookup, kind, options.maxCatalogEntries + 1,
        [&](const auto &name) {
          stop();
          return name != alreadyOffered && nameMatch(name, wanted, true).has_value();
        });
    if (list.size() <= options.maxCatalogEntries) return list;
    result.truncated = true;
    list.resize(options.maxCatalogEntries);
    if (wanted.empty()) return list;
    // Early fuzzy hits must not hide a late exact spelling. Keep a separate
    // budget for exact-case names, e.g. two server databases differing by case.
    DirectMatchBudget direct{options.maxItems, options.maxItems}, spellingBudget{1, 1};
    auto more = catalog->matchingNamespaces(lookup, kind, 2 * options.maxItems + 2,
        [&](const auto &name) {
          stop();
          if (name == alreadyOffered) return false;
          const auto score = nameMatch(name, wanted, false);
          return direct.accept(score) || (name.rfind(prefix, 0) == 0 && spellingBudget.accept(score));
        });
    list.insert(list.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    return list;
  }
  // An existing separator makes this the owner of a relation, not the
  // relation itself. Offering a complete schema.table here would duplicate
  // the table to the right of the cursor. Never consume that suffix.
  bool relationQualifierSite() const {
    if (!followingDot || parameterPrefix || nameSite.informixRemoteRelation) return false;
    if (expect != Expect::Relation && !(dialect == Dialect::SQLServer && expect == Expect::ExecuteModule) &&
        !(expect == Expect::CatalogObject && (objectKind == CatalogObjectKind::Table ||
          objectKind == CatalogObjectKind::View || objectKind == CatalogObjectKind::MaterializedView)))
      return false;
    return qualifier.empty() || (qualifier.size() == 1 &&
        (dialect == Dialect::SQLServer || dialect == Dialect::Trino));
  }
  void relationQualifiers() {
    if (!catalog || (nameSite.sqlServerSchemaBoundView && !qualifier.empty())) return;
    auto lookup = names;
    if (!qualifier.empty()) {
      lookup.database = qualifier.front();
      if (lookup.database != names.database) lookup.schema.clear();
    }
    const auto offer = [&](const std::string &name, bool database) {
      if (!name.empty())
        add(name, spelling(name, quotedPrefix), database ? "database" : "schema",
            database ? CompletionKind::Database : CompletionKind::Schema, database ? 120 : 118);
    };
    const auto list = [&](CatalogObjectKind kind) {
      const auto &current = kind == CatalogObjectKind::Database ? lookup.database : lookup.schema;
      for (const auto &name : namespaceNames(lookup, kind, current))
        offer(name, kind == CatalogObjectKind::Database);
    };
    if (mysqlDatabaseQualifier() || (qualifier.empty() && !nameSite.sqlServerSchemaBoundView &&
        (dialect == Dialect::SQLServer || dialect == Dialect::Trino))) {
      offer(lookup.database, true);
      if (dialect == Dialect::Trino) trinoCatalogPrefixes();
      else list(CatalogObjectKind::Database);
      if (mysqlDatabaseQualifier()) return;
      // db..table and db.schema.table cannot start with a local schema.
      auto it = nextCompletionToken();
      if (it != tokens.end() && isSymbol(*it, ".")) {
        advanceCompletionToken(it);
        if (it != tokens.end() && ident(*it)) advanceCompletionToken(it);
        if (it != tokens.end() && isSymbol(*it, ".")) return;
      }
    }
    offer(lookup.schema, false);
    list(CatalogObjectKind::Schema);
    if (dialect == Dialect::SQLServer) return;
    // Offline snapshots can contain tables without separate schema objects.
    // Materialize at most one matching relation per namespace.
    std::set<std::string> seen;
    const auto wanted = fold(prefix);
    const auto sources = catalog->matchingRelations(lookup, options.maxCatalogEntries + 1,
        [&](const std::string &, const std::string &schema, const std::string &, ObjectKind) {
          stop();
          return !schema.empty() && nameMatch(schema, wanted, true) && seen.insert(schema).second;
        });
    result.truncated |= sources.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(sources.size(), options.maxCatalogEntries); ++i)
      offer(sources[i].schema, false);
  }
  void relations() {
    if (nameSite.informixRemoteRelation) return;
    const auto kind = nameSite.kind;
    const bool onlyFunctions = kind == NameCompletionKind::RowFunction;
    if (dialect == Dialect::SQLServer && qualifier.empty() && !quotedPrefix && !onlyFunctions &&
        kind != NameCompletionKind::SqlServerAlterIndexRelation && !privilegeRelation) {
      const auto &tables = routineHeader ? routine.sqlServerLocalTables : names.sqlServerTables;
      if (tables)
        for (const auto &entry : *tables) {
          stop();
          const auto name = routineHeader && !entry.variable.empty()
              ? sqlServerVariableSpelling(entry.origin, entry.name()) : entry.name();
          add(name, name, entry.readOnly ? "read-only table parameter" : "table variable declared earlier in this batch",
              CompletionKind::Table, 150);
        }
      if (routineHeader && routine.ast.sqlServerTrigger && !routine.ast.sqlServerTrigger->relation.empty() &&
          !parameterPrefix && !nameSite.sqlServerTableVariable) {
        add("inserted", spelling("inserted", quotedPrefix), "trigger INSERTED rowset", CompletionKind::Table, 150);
        add("deleted", spelling("deleted", quotedPrefix), "trigger DELETED rowset", CompletionKind::Table, 150);
      }
      if (parameterPrefix || nameSite.sqlServerTableVariable) return;
    }
    const bool physicalRelation = nameSite.informixDatabase.has_value() ||
                                  privilegeRelation || kind == NameCompletionKind::LockRelation ||
                                  kind == NameCompletionKind::SqlServerAlterIndexRelation;
    if (qualifier.empty() && !onlyFunctions && kind != NameCompletionKind::Relation && !physicalRelation) {
      const bool nativeMySqlWith = dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
          kind != NameCompletionKind::None;
      if (!nativeMySqlWith)
        for (const auto &cte : ctes)
          add(cte, spelling(cte, quotedPrefix), "CTE", CompletionKind::Table, 130);
      for (const auto &cte : nameSite.ctes)
        add(cte, spelling(cte, quotedPrefix), "CTE", CompletionKind::Table, 130);
    }
    if ((dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::Firebird) &&
        (kind == NameCompletionKind::RowSource || onlyFunctions))
      functions(Invocation::RowSource);
    if (dialect==Dialect::PostgreSQL && kind != NameCompletionKind::Relation && !physicalRelation &&
        kind != NameCompletionKind::TableQuery && (qualifier.empty() ||
        (qualifier.size()==1 && qualifier.front()=="pg_catalog"))) {
      const bool opened = openingParenthesisFollows();
      for (const auto *function:{"generate_series","unnest"}) {
        const auto name=spelling(function,quotedPrefix);
        add(function,name+(opened?"":"()"),"PostgreSQL set-returning function",CompletionKind::Function,105,
            name.size()+(opened?0:1));
      }
    }
    if (dialect == Dialect::SQLite && (kind == NameCompletionKind::RowSource || onlyFunctions) &&
        qualifier.size() <= 1) {
      const bool opened = openingParenthesisFollows();
      for (const auto walk : {SqliteJsonWalkKind::Each, SqliteJsonWalkKind::Tree,
                              SqliteJsonWalkKind::BinaryEach, SqliteJsonWalkKind::BinaryTree}) {
        if (!sqliteJsonWalkAvailable(options.language, walk)) continue;
        const std::string function(sqliteJsonWalkName(walk));
        const auto name = spelling(function, quotedPrefix);
        add(function, name + (opened ? "" : "()"), "SQLite JSON row source", CompletionKind::Function,
            115, name.size() + (opened ? 0 : 1));
      }
    }
    if (dialect == Dialect::H2 && kind == NameCompletionKind::RowSource &&
        !quotedPrefix && qualifier.size() <= 1) {
      const bool opened = openingParenthesisFollows();
      for (const auto *entry : {"SYSTEM_RANGE", "GENERATE_SERIES", "UNNEST", "TABLE", "TABLE_DISTINCT"}) {
        const std::string_view function(entry);
        if (!qualifier.empty() && function != "SYSTEM_RANGE" && function != "GENERATE_SERIES") continue;
        const std::string name = entry;
        add(name, name + (opened ? "" : "()"), "H2 row function", CompletionKind::Function, 115,
            name.size() + (opened ? 0 : 1));
      }
    }
    if (dialect == Dialect::Snowflake && !quotedPrefix && qualifier.empty()) {
      const bool opened = openingParenthesisFollows();
      if (kind == NameCompletionKind::RowFunction)
        add("FLATTEN", opened ? "FLATTEN" : "FLATTEN(INPUT => )", "Snowflake semi-structured row source",
            CompletionKind::Function, 115, opened ? 7 : 17);
      else if (kind == NameCompletionKind::RowSource)
        add("TABLE", opened ? "TABLE" : "TABLE(FLATTEN(INPUT => ))", "Snowflake semi-structured row source",
            CompletionKind::Function, 115, opened ? 5 : 23);
    }
    if (dialect == Dialect::Trino && qualifier.empty() && !onlyFunctions) trinoCatalogPrefixes();
    if (options.language.extension == SqlExtension::ClickHouse &&
        (kind == NameCompletionKind::RowSource || onlyFunctions) && qualifier.empty() && !quotedPrefix &&
        (cursorQuery ? cursorQuery->kind == StatementKind::Select : wordAt(before, 0, "SELECT"))) {
      const bool opened = openingParenthesisFollows();
      add("merge", opened ? "merge" : "merge('')", "ClickHouse table name pattern",
          CompletionKind::Function, 115, opened ? 5 : 7);
    }
    if (dialect == Dialect::Trino && kind == NameCompletionKind::RowSource &&
        !quotedPrefix && qualifier.empty()) {
      const bool opened = openingParenthesisFollows();
      add("UNNEST", opened ? "UNNEST" : "UNNEST()", "Trino ARRAY / MAP row source",
          CompletionKind::Function, 115, opened ? 6 : 7);
    }
    if (dialect == Dialect::SQLServer) {
      const auto lead = before.empty() ? std::string{} : fold(before.back().value);
      const bool querySource = lead == "FROM" || lead == "JOIN" || lead == "APPLY" ||
                               lead == "." || lead == ",";
      if (kind == NameCompletionKind::RowSource || onlyFunctions ||
          (!physicalRelation && kind == NameCompletionKind::None && querySource))
        functions(Invocation::RowSource);
    }
    if (!catalog) return;
    if (onlyFunctions) {
      if (dialect == Dialect::SQLServer) catalogPrefixes();
      return;
    }
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None && !physicalRelation)
      objects(CatalogObjectKind::Synonym);
    std::set<std::string> schemas;
    const auto listing = matchingRelations({}, schemas);
    for (const auto &table : listing) {
      stop();
      if (!table.schema.empty())
        schemas.insert(table.schema);
      const auto ns = mysqlDatabaseQualifier() ? table.database : table.schema;
      if (!catalogQualifierMatches(table.database, table.schema)) continue;
      const bool qualify = qualifiesCatalogName(table.schema);
      auto label = catalogLabel(table.schema,table.name);
      auto insert = spelling(table.name, quotedPrefix);
      auto replacement = result.replacement;
      std::string_view filterText;
      const bool temporary = table.sessionTemporary ||
          (tempDbTable(table.database, table.name, table.kind) && key(table.schema) == "DBO");
      if (sqlServerSchemaGap() && !temporary && (key(table.database) != key(names.database) || names.schema.empty())) {
        // The remote default is unknown. Offer an explicit schema, replacing
        // only the second dot and the name, never an intervening comment.
        if (!includeSchemaGap(replacement)) continue;
        label = table.schema + "." + table.name;
        filterText = table.name;
        insert = spelling(table.schema, true) + "." + insert;
      } else if (qualify) {
        insert = spelling(table.schema) + "." + insert;
      }
      add(label, insert, ns + (catalog->current() ? "" : " · cached"),
          table.kind == ObjectKind::Table ? CompletionKind::Table
            :table.kind==ObjectKind::MaterializedView?CompletionKind::MaterializedView:CompletionKind::View,
          125, std::string::npos, 0, replacement, filterText, table.comment);
    }
    if (qualifier.empty())
      for (const auto &schema : schemas)
        add(schema, spelling(schema, quotedPrefix) + qualifierSuffix(), "schema",
            CompletionKind::Schema, 118);
    catalogPrefixes();
  }
  void catalogPrefixes() {
    if (!catalog || parameterPrefix ||
        (dialect == Dialect::SQLServer && expect == Expect::Relation && openingParenthesisFollows())) return;
    // In a scalar expression, resolving a column or a callable is stronger
    // evidence than the first component of a possible function path.
    const int schemaPriority = expect == Expect::Expression ? 82 : 118;
    const int databasePriority = expect == Expect::Expression ? 80 : 120;
    if ((dialect == Dialect::SQLServer || (names.olapCatalogs && names.separateMySqlSchema)) && qualifier.empty()) {
      if (!names.schema.empty())
        add(names.schema, spelling(names.schema, quotedPrefix) + qualifierSuffix(), "schema",
            CompletionKind::Schema, schemaPriority);
      for (const auto &schema : namespaceNames(names, CatalogObjectKind::Schema, names.schema))
        add(schema, spelling(schema, quotedPrefix) + qualifierSuffix(), "schema", CompletionKind::Schema, schemaPriority);
    }
    if (nameSite.sqlServerSchemaBoundView) return;
    if (qualifier.empty() && (mysqlDatabaseQualifier() || names.olapCatalogs || dialect == Dialect::SQLServer)) {
      if (!prefix.empty() && !names.database.empty())
        add(names.database, spelling(names.database, quotedPrefix) + qualifierSuffix(), "database",
            CompletionKind::Database, databasePriority);
      // A suppressed current name must not consume the peer listing cap.
      for (const auto &database : namespaceNames(names, CatalogObjectKind::Database, names.database))
        add(database, spelling(database, quotedPrefix) + qualifierSuffix(), "database",
            CompletionKind::Database, databasePriority);
    } else if ((dialect == Dialect::SQLServer || dialect == Dialect::Trino || names.olapCatalogs) &&
               qualifier.size() == 1) {
      auto target = names;
      if (names.olapCatalogs) target.separateMySqlSchema = true;
      target.database = qualifier.front();
      if (target.database != names.database) target.schema.clear();
      if (!target.schema.empty())
        add(target.schema, spelling(target.schema, quotedPrefix) + qualifierSuffix(), "schema of " + target.database,
            CompletionKind::Schema, 90);
      for (const auto &schema : namespaceNames(target, CatalogObjectKind::Schema, target.schema))
        add(schema, spelling(schema, quotedPrefix) + qualifierSuffix(), "schema of " + target.database,
            CompletionKind::Schema, 90);
    }
  }
  void sqlServerFunctionPrefixes() {
    if (dialect != Dialect::SQLServer || !catalog || expect != Expect::Expression ||
        (!expressionSlot && !nameSite.expression) || parameterPrefix || sqlServerInstanceMethod ||
        nameSite.sqlServerStaticMethod || nameSite.sqlServerFullText != SqlServerFullTextCompletion::None ||
        qualifier.size() > 1 || (qualifier.empty() && prefix.empty()) || openingParenthesisFollows())
      return;
    // A visible alias followed by a dot is a row, even if the server also
    // has a database with the same spelling. Keep column completion local.
    if (!qualifier.empty()) {
      const auto owner = relationKey(qualifier.front());
      for (const auto &sourceTable : visible) {
        stop();
        if (relationKey(sourceTable.alias) == owner) return;
      }
    }
    catalogPrefixes();
  }
  void trinoCatalogPrefixes() {
    if (!catalog) return;
    auto lookup = names;
    lookup.database.clear();
    const auto catalogs = catalog->listObjects(lookup, CatalogObjectKind::Database, options.maxCatalogEntries + 1);
    result.truncated |= catalogs.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(catalogs.size(), options.maxCatalogEntries); ++i) {
      stop();
      const auto &name = catalogs[i].name;
      add(name, spelling(name, quotedPrefix) + qualifierSuffix(), "Trino catalog", CompletionKind::Database, 65);
    }
  }
  void objects(CatalogObjectKind kind, std::optional<bool> tableValued = {}) {
    if(!catalog)return;
    if (qualifier.empty() && ((kind == CatalogObjectKind::Database &&
        (dialect == Dialect::SQLServer || mysqlDatabaseQualifier())) ||
        (kind == CatalogObjectKind::Schema && dialect == Dialect::SQLServer))) {
      const bool databases = kind == CatalogObjectKind::Database;
      for (const auto &name : namespaceNames(names, kind))
        add(name, spelling(name, quotedPrefix), databases ? "database" : "schema",
            databases ? CompletionKind::Database : CompletionKind::Schema, 125);
      return;
    }
    const auto publicSynonym = kind == CatalogObjectKind::Synonym &&
        nameSite.kind == NameCompletionKind::OracleSynonym ? nameSite.oraclePublicSynonym : std::optional<bool>{};
    const bool tenantObject = kind == CatalogObjectKind::TableGroup;
    if (dialect == Dialect::Trino && qualifier.empty() && kind != CatalogObjectKind::Database)
      trinoCatalogPrefixes();
    if (tenantObject && !qualifier.empty()) return;
    // SHOW CREATE and REFRESH resolve typed objects rather than generic
    // relation slots, but their catalog and database prefixes are identical.
    const bool olapPath = names.olapCatalogs &&
        (kind == CatalogObjectKind::Table || kind == CatalogObjectKind::View ||
         kind == CatalogObjectKind::MaterializedView || kind == CatalogObjectKind::Procedure);
    if (olapPath) catalogPrefixes();
    else if (qualifier.empty() && kind!=CatalogObjectKind::Schema && kind!=CatalogObjectKind::Database &&
       !tenantObject && !publicSynonym.value_or(false)) {
      auto spaces=catalog->listObjects(names,mysqlDatabaseQualifier()?CatalogObjectKind::Database:CatalogObjectKind::Schema,options.maxCatalogEntries+1);
      result.truncated|=spaces.size()>options.maxCatalogEntries;
      for(std::size_t i=0;i<std::min(spaces.size(),options.maxCatalogEntries);++i)
        add(spaces[i].name,spelling(spaces[i].name, quotedPrefix) + qualifierSuffix(),"namespace",CompletionKind::Schema,105);
    }
    auto emit=[&](CatalogObjectDefinition o,CompletionKind completion){
      stop();
      if (kind == CatalogObjectKind::Synonym && dialect == Dialect::Oracle) {
        const bool isPublic = o.schema == "PUBLIC";
        if (publicSynonym && *publicSynonym != isPublic) return;
        if (isPublic) {
          if (!qualifier.empty()) return;
          o.schema.clear();
        }
      }
      if (!catalogQualifierMatches(o.database, o.schema)) return;
      const bool qualify=qualifier.empty() && kind!=CatalogObjectKind::Schema && kind!=CatalogObjectKind::Database &&
        !tenantObject && !o.schema.empty() && key(o.schema)!=key(names.schema) && !mysqlDatabaseQualifier();
      const auto label=(qualify?o.schema+".":std::string{})+o.name;
      auto insert=(qualify?spelling(o.schema)+".":std::string{})+spelling(o.name,quotedPrefix);
      add(label,insert,(o.parent.empty()?o.detail:o.parent+" · "+o.detail)+(catalog->current()?"":" · cached"),completion,125,
          std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, o.comment);
    };
    if(kind==CatalogObjectKind::Table || kind==CatalogObjectKind::View || kind==CatalogObjectKind::MaterializedView) {
      const auto type = kind == CatalogObjectKind::Table ? ObjectKind::Table
          : kind == CatalogObjectKind::View ? ObjectKind::View : ObjectKind::MaterializedView;
      const auto completion = type == ObjectKind::Table ? CompletionKind::Table
          : type == ObjectKind::View ? CompletionKind::View : CompletionKind::MaterializedView;
      std::set<std::string> schemas;
      for (const auto &table : matchingRelations(type, schemas)) {
        CatalogObjectDefinition object{kind, table.database, table.schema, table.name, {}, {}};
        object.comment = table.comment;
        emit(std::move(object), completion);
      }
      return;
    }
    if(kind==CatalogObjectKind::Function || kind==CatalogObjectKind::Procedure) {
      const auto needle = fold(prefix);
      auto list = catalog->matchingRoutines(qualifiedCatalogContext(), kind == CatalogObjectKind::Procedure,
                                            options.maxCatalogEntries + 1,
          [&](const auto &database, const auto &schema, const auto &package, const auto &name) {
            stop();
            return package.empty() && catalogQualifierMatches(database, schema) &&
                   nameMatch(catalogLabel(schema, name), needle, true).has_value();
          });
      result.truncated|=list.size()>options.maxCatalogEntries;
      for(std::size_t i=0;i<std::min(list.size(),options.maxCatalogEntries);++i) {
        const auto &r = list[i];
        if (tableValued && (r.kind == RoutineKind::TableFunction) != *tableValued) continue;
        CatalogObjectDefinition object{kind, r.database, r.schema, r.name, {},
            std::to_string(r.minArguments) + "…" + std::to_string(r.maxArguments) + " arguments"};
        object.comment = r.comment;
        emit(std::move(object), kind == CatalogObjectKind::Function ? CompletionKind::Function : CompletionKind::Procedure);
      }
      return;
    }
    static const std::map<CatalogObjectKind,CompletionKind> kinds={
      {CatalogObjectKind::Database,CompletionKind::Database},{CatalogObjectKind::Schema,CompletionKind::Schema},
      {CatalogObjectKind::Index,CompletionKind::Index},{CatalogObjectKind::Sequence,CompletionKind::Sequence},
      {CatalogObjectKind::Trigger,CompletionKind::Trigger},{CatalogObjectKind::Type,CompletionKind::Type},
      {CatalogObjectKind::Synonym,CompletionKind::Synonym},{CatalogObjectKind::Package,CompletionKind::Package},
      {CatalogObjectKind::Event,CompletionKind::Event},{CatalogObjectKind::Role,CompletionKind::Keyword},
      {CatalogObjectKind::TableGroup,CompletionKind::TableGroup},
      {CatalogObjectKind::Tablespace,CompletionKind::Schema},
      {CatalogObjectKind::Publication,CompletionKind::Keyword},{CatalogObjectKind::Subscription,CompletionKind::Keyword},
      {CatalogObjectKind::ChangeStream,CompletionKind::Keyword},
      {CatalogObjectKind::Projection,CompletionKind::Table}};
    auto found=kinds.find(kind);if(found==kinds.end())return;
    auto lookup = qualifiedCatalogContext();
    if (dialect == Dialect::Trino && kind == CatalogObjectKind::Database) lookup.database.clear();
    auto list=catalog->listObjects(lookup,kind,options.maxCatalogEntries+1);
    result.truncated|=list.size()>options.maxCatalogEntries;
    for(std::size_t i=0;i<std::min(list.size(),options.maxCatalogEntries);++i)emit(list[i],found->second);
  }
  void oracleSequenceValues() {
    if (!catalog || !detail::oracleSequenceProfile({dialect, options.language.extension}) ||
        parameterPrefix || qualifier.size() > 2 || (!expressionSlot && !routineSite.scalarVariable)) return;
    if (!options.suggestSequenceNames && qualifier.empty()) return;
    if (cursorQuery && !routineSite.scalarVariable) {
      if (!oracleSequenceCursor) return;
      const auto allowed = detail::oracleSequenceSlots(*cursorQuery, oracleSequenceProjection, options.language,
                                                       [&] { stop(); });
      if (oracleSequenceCursor >= allowed.size() || !allowed[oracleSequenceCursor]) return;
    }
    const auto sequenceNames = catalog->listObjects(names, CatalogObjectKind::Sequence, options.maxCatalogEntries + 1);
    if (sequenceNames.empty()) return;
    result.truncated |= sequenceNames.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(sequenceNames.size(), options.maxCatalogEntries); ++i) {
      stop();
      const auto &sequence = sequenceNames[i];
      const std::string detail = sequence.schema.empty() ? "sequence" : "sequence · " + sequence.schema;
      const bool inCurrentSchema = sequence.schema.empty() || sequence.schema == names.schema;
      if ((qualifier.size() == 1 && qualifier.front() == sequence.name && inCurrentSchema) ||
          (qualifier.size() == 2 && qualifier.front() == sequence.schema && qualifier.back() == sequence.name)) {
        for (const std::string member : {"NEXTVAL", "CURRVAL"}) {
          const auto shadowed = [&](const auto &relation) {
            const bool matching = qualifier.size() == 1 ? qualifier.front() == relation.alias :
                relation.table.alias.empty() && qualifier == relation.table.name;
            if (!matching) return false;
            const auto table = definition(relation);
            return !table || !table->complete || std::any_of(table->columns.begin(), table->columns.end(),
                [&](const auto &column) { return column.name == member; });
          };
          if (!std::any_of(visible.begin(), visible.end(), shadowed))
            add(member, spelling(member, quotedPrefix), detail, CompletionKind::Sequence, 133,
                std::string::npos, 0, result.replacement, {}, sequence.comment);
        }
      } else if (options.suggestSequenceNames &&
                 (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == sequence.schema))) {
        const bool qualify = qualifier.empty() && !inCurrentSchema;
        const auto label = qualify ? sequence.schema + "." + sequence.name : sequence.name;
        const auto insert = qualify ? spelling(sequence.schema) + "." + spelling(sequence.name, quotedPrefix)
                                    : spelling(sequence.name, quotedPrefix);
        add(label, insert + qualifierSuffix(), detail, CompletionKind::Sequence, 121,
            std::string::npos, 0, result.replacement, {}, sequence.comment);
      }
    }
  }
  enum class Invocation { Expression, Procedure, RowSource, ExecuteScalar, TriggerFunction, EventTriggerFunction };
  bool oracleCollectionMembers(Invocation site) {
    if (dialect != Dialect::Oracle || options.language.extension != SqlExtension::None ||
        !routineHeader || parameterPrefix || qualifier.empty() || qualifier.size() > 2 ||
        (site != Invocation::Expression && site != Invocation::Procedure) ||
        (routineQueryContext && routineQueryContext->environment == SemanticEnvironment::Sql)) return false;
    const bool procedure = site == Invocation::Procedure;
    for (auto scope = visibleRoutineScope(); scope; scope = routine.ast.scopes[scope].parent) {
      for (const auto id : routine.ast.scopes[scope].symbols) {
        stop();
        const auto &symbol = routine.ast.symbols[id];
        if (key(symbol.name) != key(qualifier.back()) || !routineSymbolVisible(symbol, cursor) ||
            !sqlRoutineSymbolVisible(routine.ast, symbol) ||
            (qualifier.size() == 2 && key(routineSymbolLabel(routine.ast, symbol)) != key(qualifier.front())))
          continue;
        const auto *base = &symbol;
        while (!base->oracleCollectionType && base->typeSource && base->typeSourceFields.empty())
          base = &routine.ast.symbols.at(base->typeSource);
        auto kind = OracleCollectionKind::Varray;
        if (base->oracleCollectionType) {
          const auto &type = routine.ast.oracleCollectionTypes.at(base->oracleCollectionType);
          kind = type.index ? OracleCollectionKind::AssociativeArray :
                  type.varrayLimit ? OracleCollectionKind::Varray : OracleCollectionKind::NestedTable;
        } else if (!oracleSystemVarray(base->type.name)) {
          return false;
        }
        if (procedure && !routineSymbolWritable({dialect, options.language.extension}, symbol)) return true;
        const bool opened = openingParenthesisFollows();
        for (const auto &method : oracleCollectionMethods) {
          if (method.procedure() != procedure || !method.maxArguments(kind)) continue;
          const std::string name(method.name);
          // Collection methods such as EXISTS and DELETE are syntax here.
          const auto insert = quotedPrefix ? quote(name) : name;
          const bool arguments = method.minimum && !opened;
          add(name, arguments ? insert + "()" : insert, "PL/SQL collection method",
              procedure ? CompletionKind::Procedure : CompletionKind::Function, 154,
              arguments ? insert.size() + 1 : insert.size());
        }
        return true;
      }
    }
    return false;
  }
  bool db2OlapSite() {
    // A nested SELECT starts a new scope, even inside an outer OLAP argument.
    // Prefer the query containing the probe. Only inspect expressions on its
    // path, never an unrelated window or an enclosing query's expressions.
    if (cursorQuery) {
      if (cursorQuery->kind != StatementKind::Select) return false;
      const auto at = routineQueryContext ? result.replacement.begin : result.replacement.begin - base;
      std::vector<ExprId> pending;
      const auto available = [&](ExprId root) {
        stop();
        if (!root) return false;
        const auto &top = cursorQuery->expressions.at(root);
        if (at < top.origin.begin || at >= top.origin.end) return false;
        pending.push_back(root);
        while (!pending.empty()) {
          stop();
          const auto &expr = cursorQuery->expressions.at(pending.back());
          pending.pop_back();
          if (at < expr.origin.begin || at >= expr.origin.end) continue;
          if (expr.origin.begin == at && (expr.kind == ExprKind::Name || expr.kind == ExprKind::Call ||
                                          expr.kind == ExprKind::Window))
            return true;
          if (expr.kind == ExprKind::Window) continue;
          const auto kind = callKind(expr, dialect);
          if (kind == RoutineKind::Window || kind == RoutineKind::Aggregate) continue;
          pending.insert(pending.end(), expr.operands.begin(), expr.operands.end());
        }
        return false;
      };
      for (const auto &projection : cursorQuery->projections)
        if (available(projection.expression)) return true;
      for (const auto &key : cursorQuery->orderBy)
        if (available(key.expression)) return true;
      return false;
    }
    // Incomplete SQL may not yield a query yet. Walk only the active block.
    std::size_t depth = 0;
    for (auto i = before.size(); i > 0;) {
      if ((i & 63u) == 0) stop();
      const auto &t = before[--i];
      if (isSymbol(t, ")")) { ++depth; continue; }
      if (isSymbol(t, "(")) {
        if (depth) { --depth; continue; }
        if (!i || before[i - 1].kind != TokenKind::Word) continue;
        const auto owner = fold(before[i - 1].value);
        if (owner == "OVER") return false;
        if (i >= 2 && isSymbol(before[i - 2], ".")) continue;
        const auto op = builtinOperator(dialect, {owner}, {false}, 0);
        if (op && (op->kind == RoutineKind::Window || op->kind == RoutineKind::Aggregate))
          return false;
        continue;
      }
      if (depth || t.kind != TokenKind::Word) continue;
      const auto keyword = fold(t.value);
      if (keyword == "SELECT") return true;
      if (keyword == "ORDER" && wordAt(before, i + 1, "BY")) return !windowOpening;
      if (keyword == "WHERE" || keyword == "HAVING" || keyword == "GROUP" || keyword == "ON" ||
          keyword == "FROM" || keyword == "VALUES" || keyword == "FETCH") return false;
    }
    return false;
  }
  void functions(Invocation site = Invocation::Expression) {
    if (dialect == Dialect::SQLServer && parameterPrefix && site == Invocation::Expression &&
        !prefix.empty() && prefix.front() == '@' && prefix.compare(0, 2, "@@") != 0) return;
    if (oracleCollectionMembers(site)) return;
    const bool tableValued = site == Invocation::RowSource;
    const bool procedure = site == Invocation::Procedure || (tableValued && dialect == Dialect::Firebird);
    const bool trigger = site == Invocation::TriggerFunction;
    const bool eventTrigger = site == Invocation::EventTriggerFunction;
    const bool bareCall = dialect == Dialect::SQLServer && (procedure || site == Invocation::ExecuteScalar);
    const bool opened = openingParenthesisFollows();
    if (dialect == Dialect::Teradata && site == Invocation::Expression && qualifier.empty() &&
        !quotedPrefix && cursorQuery && cursorQuery->teradataSample)
      add("SAMPLEID", "SAMPLEID", "Teradata sample number", CompletionKind::Keyword, 136);
    if (dialect == Dialect::Trino && site == Invocation::Expression && qualifier.empty() && !quotedPrefix) {
      add("CURRENT_PATH", "CURRENT_PATH", "current SQL path", CompletionKind::Function, 90);
      if (featureStatus(dialect, options.language, SqlFeature::TrinoCurrentNamespace) == FeatureStatus::Available) {
        add("CURRENT_CATALOG", "CURRENT_CATALOG", "current catalog", CompletionKind::Function, 90);
        add("CURRENT_SCHEMA", "CURRENT_SCHEMA", "current schema", CompletionKind::Function, 90);
      }
    }
    if (postgresMergeReturning && !procedure && !tableValued && qualifier.empty() && !quotedPrefix) {
      add("MERGE_ACTION", opened ? "MERGE_ACTION" : "MERGE_ACTION()",
          "write action for this row", CompletionKind::Function, 135);
    }
    auto call = [&](const std::string &label, const std::string &name,
                    const std::string &detail, CompletionKind kind,
                    int priority, std::string_view comment = {}) {
      const bool parentheses = bareCall || opened;
      add(label, name + (parentheses ? "" : "()"), detail, kind, priority,
          parentheses ? name.size() : name.size() + 1, 0, result.replacement, {}, comment);
    };
    if (nameSite.mysqlIndexExpression) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
            featureStatus(dialect, options.language, SqlFeature::MySqlExpressionIndex) == FeatureStatus::Available) {
          if (nameSite.mysqlIndexCastInput) {
            call("JSON_EXTRACT", "JSON_EXTRACT", "从 JSON 文档提取索引值", CompletionKind::Function, 151);
            call("JSON_KEYS", "JSON_KEYS", "提取 JSON 对象的键数组", CompletionKind::Function, 142);
          }
          // Immediately after CASE both WHEN and a simple selector are legal.
          if (nameSite.keywords.size() == 1 && nameSite.keywords.front() == "WHEN")
            grammarKeyword("WHEN", "CASE WHEN", 150);
          call("IF", "IF", "IF(条件, 命中值, 其他值)", CompletionKind::Function, 141);
          if (!opened) {
            const auto next = nextCompletionToken();
            const bool when = next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "WHEN";
            grammarKeyword(when ? "CASE" : "CASE WHEN ", "CASE WHEN 条件 THEN 表达式 ELSE NULL END", 140);
          }
          for (const auto *name : {"IFNULL", "NULLIF", "COALESCE", "CAST", "UPPER", "SUBSTRING",
                                   "CONCAT", "REPLACE", "ROUND", "CHAR_LENGTH", "LENGTH"})
            call(name, name, "函数索引表达式", CompletionKind::Function, 120);
        }
        for (const auto *name : {"JSON_DEPTH", "JSON_LENGTH"})
          call(name, name, "expression index function", CompletionKind::Function, 120);
        if (dialect != Dialect::TiDB)
          for (const auto *name : {"ABS", "LOWER", "TRIM"})
            call(name, name, "expression index function", CompletionKind::Function, 120);
      }
      return;
    }
    if (isDorisGrammar(options.language.extension) && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      call("CAST", "CAST", "CAST(表达式 AS 目标类型)", CompletionKind::Function, 85);
      if (!detail::dorisBefore4(options.language))
        call("TRY_CAST", "TRY_CAST", "TRY_CAST(表达式 AS 目标类型)", CompletionKind::Function, 85);
    }
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
        site == Invocation::Expression && qualifier.empty() && !quotedPrefix && !parameterPrefix)
      call("CONVERT", "CONVERT", "CONVERT(expr, type) / CONVERT(expr USING charset)", CompletionKind::Function, 85);
    if (site == Invocation::Expression && qualifier.empty() && !quotedPrefix && !parameterPrefix &&
        nameSite.mySqlFullText != MySqlFullTextCompletion::Term &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlFullTextSearch)) {
      add("MATCH", opened ? "MATCH" : "MATCH() AGAINST ('')", "full-text relevance",
          CompletionKind::Function, 85, opened ? 5 : 6);
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(17) && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix)
      for (const auto *name : {"JSON_EXISTS", "JSON_VALUE", "JSON_QUERY"})
        call(name, name, "PostgreSQL SQL/JSON", CompletionKind::Function, 85);
    if (options.language.extension == SqlExtension::ClickHouse && site == Invocation::Expression &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      for (const auto &function : clickHouseArrayFunctions)
        call(function.name, function.name, "ClickHouse higher-order array function", CompletionKind::Function, 85);
      for (const auto *function : {"map", "mapKeys", "mapValues", "mapFromArrays", "MAP_FROM_ARRAYS"})
        call(function, function, "ClickHouse Map", CompletionKind::Function, 85);
      for (const auto *function : {"array", "arrayElement", "arrayElementOrNull"})
        call(function, function, "ClickHouse Array", CompletionKind::Function, 85);
      for (const auto *function : {"tuple", "tupleElement"})
        call(function, function, "ClickHouse Tuple", CompletionKind::Function, 85);
    }
    if (options.language.extension == SqlExtension::DuckDb && site == Invocation::Expression &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      for (const std::string function : {"list_transform", "list_filter", "list_reduce"}) {
        const std::string placeholder = function == "list_reduce" ? "lambda acc, x: " : "lambda x: ";
        const auto snippet = function + "(list, " + placeholder + ")";
        add(function, opened ? function : snippet, "DuckDB higher-order list function", CompletionKind::Function,
            85, function.size() + (opened ? 0 : 1), opened ? 0 : 4);
      }
    }
    if (options.language.extension == SqlExtension::DuckDb && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix)
      call("COLUMNS", "COLUMNS", "DuckDB column selection", CompletionKind::Function, 85);
    if (options.language.extension == SqlExtension::StarRocks && site == Invocation::Expression &&
        !before.empty() && wordAt(before, before.size() - 1, "QUALIFY") &&
        qualifier.empty() && !quotedPrefix) {
      for (const auto *name : {"ROW_NUMBER", "RANK", "DENSE_RANK"}) {
        const std::string insertion = opened ? name : std::string(name) + "()";
        add(name, insertion, "StarRocks ranking function", CompletionKind::Function, 155, insertion.size());
      }
    }
    const auto routinePrefix = [&](const std::string &database, const std::string &schema,
                                   const std::string &package) -> std::optional<std::vector<std::string>> {
      if (package.empty()) {
        if (!catalogQualifierMatches(database, schema)) return {};
        const bool qualify = qualifier.empty() && !schema.empty() &&
            ((dialect == Dialect::SQLServer && !procedure) || dialect == Dialect::Db2 ||
             key(schema) != key(names.schema)) &&
            !mysqlDatabaseQualifier();
        return qualify ? std::vector<std::string>{schema} : std::vector<std::string>{};
      }
      if (dialect == Dialect::Firebird && database == names.database) {
        if (qualifier.empty()) return std::vector<std::string>{package};
        if (qualifier.size() == 1 && key(qualifier.front()) == key(package)) return std::vector<std::string>{};
        return {};
      }
      if (dialect != Dialect::Oracle || database != names.database) return {};
      if (qualifier.empty()) {
        if (!schema.empty() && key(schema) != key(names.schema)) return std::vector<std::string>{schema, package};
        return std::vector<std::string>{package};
      }
      if (qualifier.size() == 1) {
        if (key(qualifier.front()) == key(schema)) return std::vector<std::string>{package};
        if (key(qualifier.front()) == key(package) &&
            (names.schema.empty() || key(schema) == key(names.schema))) return std::vector<std::string>{};
      } else if (qualifier.size() == 2 && key(qualifier[0]) == key(schema) &&
                 key(qualifier[1]) == key(package)) {
        return std::vector<std::string>{};
      }
      return {};
    };
    const bool indexExpression = indexExpressionList ||
        (cursorQuery && cursorQuery->kind == StatementKind::Create &&
         cursorQuery->ddl && cursorQuery->ddl->object == ObjectKind::Index &&
         dialect == Dialect::PostgreSQL);
    const auto emit = [&](const RoutineDefinition &r, std::string_view category) {
      if (site == Invocation::Expression && options.language.extension == SqlExtension::Dameng &&
          (!routineQueryContext || routineQueryContext->environment == SemanticEnvironment::Sql) &&
          damengOutputSignature(r)) return;
      if (site == Invocation::ExecuteScalar && options.language.extension == SqlExtension::Dameng &&
          !damengModuleFunction(r)) return;
      if (r.procedure != procedure || trigger != (r.kind == RoutineKind::TriggerFunction) ||
          eventTrigger != (r.kind == RoutineKind::EventTriggerFunction)) return;
      if (tableValued && dialect == Dialect::Firebird && r.kind != RoutineKind::TableFunction) return;
      if (r.proceduralScope) {
        const bool scoped = qualifier.size() == 1 && r.proceduralLabel == qualifier.front();
        if (r.oracleRecordType && !options.language.oracleAtLeast(18)) return;
        if (scoped || (qualifier.empty() && r.proceduralUnqualified))
          call(r.name, spelling(r.name, quotedPrefix), r.oracleRecordType
                   ? "PL/SQL record constructor" : "local PL/SQL subprogram",
               r.procedure ? CompletionKind::Procedure : CompletionKind::Function, 152);
        return;
      }
      if (indexExpression &&
          (r.kind == RoutineKind::Aggregate || r.kind == RoutineKind::Window ||
           r.kind == RoutineKind::TableFunction || r.volatility == FunctionVolatility::Stable ||
           r.volatility == FunctionVolatility::Volatile)) return;
      if (dialect == Dialect::SQLServer && !procedure &&
          (r.kind == RoutineKind::TableFunction) != tableValued) return;
      if (dialect == Dialect::Oracle && !procedure) {
        if (r.oracleSqlMacro) {
          if (featureStatus(dialect, options.language, oracleMacroFeature(*r.oracleSqlMacro)) != FeatureStatus::Available)
            return;
          const bool procedural = routineQueryContext &&
              routineQueryContext->environment != SemanticEnvironment::Sql;
          if (!procedural && (*r.oracleSqlMacro == OracleSqlMacroKind::Table) != tableValued)
            return;
        } else if (tableValued && r.kind != RoutineKind::TableFunction) {
          return;
        }
      }
      if (site == Invocation::ExecuteScalar && r.kind != RoutineKind::Scalar &&
          r.kind != RoutineKind::Unknown) return;
      if (tableValued && dialect == Dialect::PostgreSQL &&
          (r.kind == RoutineKind::Aggregate || r.kind == RoutineKind::Window)) return;
      if (!procedure && dialect == Dialect::PostgreSQL && r.schema == "pg_catalog") {
        const auto name = fold(r.name);
        if (name == "MODE" || name == "PERCENTILE_DISC" || name == "PERCENTILE_CONT") return;
      }
      const auto scope = routinePrefix(r.database, r.schema, r.packageName);
      if (!scope) return;
      std::string label, insertion;
      for (const auto &part : *scope) {
        label += part + ".";
        insertion += spelling(part) + ".";
      }
      if (!r.packageName.empty() && !scope->empty())
        add(label.substr(0, label.size() - 1), insertion, dialect == Dialect::Firebird ? "Firebird package" : "Oracle package",
            CompletionKind::Package, 115);
      const bool onDb2Path = dialect == Dialect::Db2 && names.db2RoutinePath &&
          db2PathContains(*names.db2RoutinePath, r.schema);
      const auto name = insertion + spelling(r.name, quotedPrefix);
      const auto detail = std::to_string(r.minArguments) + ".." + (r.variadic ? "*" : std::to_string(r.maxArguments)) +
          " args" + std::string(category) + (onDb2Path ? " · SQL path" : "");
      if (sqlServerSchemaGap()) {
        // A dotted routine reference needs an explicit owner. Do not
        // borrow the active database's schema or swallow comments.
        auto replacement = result.replacement;
        if (!includeSchemaGap(replacement)) return;
        const auto qualified = spelling(r.schema, true) + "." + name;
        const bool appendParens = !bareCall && !opened;
        add(r.schema + "." + r.name, qualified + (appendParens ? "()" : ""), detail,
            procedure ? CompletionKind::Procedure : CompletionKind::Function,
            110, qualified.size() + (appendParens ? 1 : 0), 0, replacement, r.name, r.comment);
      } else if (dialect == Dialect::Firebird && procedure && r.minArguments == 0)
        add(label + r.name, name, detail, CompletionKind::Procedure, 110,
            std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, r.comment);
      else
        call(label + r.name, name, detail, procedure ? CompletionKind::Procedure : CompletionKind::Function,
             onDb2Path ? 125 : 110, r.comment);
    };
    const bool handlerRead = nameSite.mysqlHandlerExpression ||
        (cursorQuery && cursorQuery->mysqlHandler &&
            cursorQuery->mysqlHandler->action == MySqlHandlerAction::Read);
    const bool eventSchedule = routine.ast.mysqlEvent &&
        std::any_of(routine.ast.nodes.begin(), routine.ast.nodes.end(), [&](const auto &node) {
          return node.kind == ProceduralKind::EventScheduleExpression &&
                 node.expression.begin <= result.replacement.begin &&
                 result.replacement.begin < node.expression.end;
        });
    const bool oracleProceduralCall = dialect == Dialect::Oracle && routineHeader &&
        (routineSite.oracleProcedureName || routineSite.oracleScalarInitializer ||
         (routineQueryContext && routineQueryContext->environment != SemanticEnvironment::Sql));
    const bool standardQualifier = (qualifier.size() == 1 && qualifier.front() == "STANDARD") ||
        (qualifier.size() == 2 && qualifier.front() == "SYS" && qualifier.back() == "STANDARD");
    if (oracleProceduralCall && options.language.extension == SqlExtension::None &&
        site == Invocation::Expression && !parameterPrefix && !quotedPrefix && (qualifier.empty() || standardQualifier)) {
      for (const std::string builtin : {"SQLCODE", "SQLERRM"}) {
        const auto shadowed = qualifier.empty() && routineQueryContext &&
            (std::any_of(routineQueryContext->localSymbols().begin(), routineQueryContext->localSymbols().end(),
                         [&](const auto &symbol) { return symbol.name.size() == 1 && symbol.name.front() == builtin; }) ||
             std::any_of(routineQueryContext->routines.begin(), routineQueryContext->routines.end(),
                         [&](const auto &routine) {
                           return routine.proceduralScope && routine.proceduralUnqualified && routine.name == builtin;
                         }));
        if (shadowed) continue;
        if (builtin == "SQLCODE")
          add(builtin, builtin, "current PL/SQL error code", CompletionKind::Function, 140);
        else
          call(builtin, builtin, "message for a PL/SQL error code", CompletionKind::Function, 140);
      }
    }
    if (!eventSchedule && !handlerRead && routineQueryContext)
      for (const auto &r : routineQueryContext->routines)
        if (!r.name.empty() && (!r.proceduralScope || oracleProceduralCall)) emit(r, " · current routine");
    if (oracleProceduralCall && !routineQueryContext)
      forEachOracleLocalCallable(routine.ast, visibleRoutineScope(), cursor,
          [&](auto kind, auto id, bool unqualified) {
        stop();
        auto signature = kind == OracleLocalCallable::Subprogram
            ? oracleLocalSignature(routine.ast, routine.ast.oracleSubprograms[id])
            : kind == OracleLocalCallable::RecordConstructor ? oracleRecordSignature(routine.ast, id)
                                                             : oracleCollectionSignature(routine.ast, id);
        signature.proceduralUnqualified = unqualified;
        emit(signature, {});
      });
    if (!eventSchedule && !handlerRead && catalog) {
      const auto wanted=fold(prefix);
      const auto matches = [&](const std::string &database, const std::string &schema,
                               const std::string &package, const std::string &routine, bool fuzzy) -> std::optional<int> {
        stop();
        const auto scope = routinePrefix(database, schema, package);
        if (!scope) return {};
        // Existing exact lookups include schema in the non-package display name.
        if (package.empty()) return nameMatch(catalogLabel(schema, routine), wanted, fuzzy);
        std::string label;
        for (const auto &part : *scope) label += part + ".";
        if (const auto direct = nameMatch(label + routine, wanted, fuzzy)) return direct;
        if (!scope->empty()) return nameMatch(label.substr(0, label.size() - 1), wanted, fuzzy);
        return {};
      };
      const auto lookup = qualifiedCatalogContext();
      auto listing = prefix.empty() && qualifier.empty()
          ? catalog->listRoutines(lookup, procedure, options.maxCatalogEntries + 1)
          : catalog->matchingRoutines(lookup, procedure, options.maxCatalogEntries + 1,
              [&](const auto &database, const auto &schema, const auto &package, const auto &routine) {
                return matches(database, schema, package, routine, true).has_value();
              });
      if (listing.size() > options.maxCatalogEntries) {
        listing.resize(options.maxCatalogEntries);
        result.truncated = true;
        if (!wanted.empty()) {
          DirectMatchBudget budget{options.maxItems, options.maxItems};
          auto direct = catalog->matchingRoutines(lookup, procedure, 2 * options.maxItems,
              [&](const auto &database, const auto &schema, const auto &package, const auto &routine) {
                return budget.accept(matches(database, schema, package, routine, false));
              });
          listing.insert(listing.end(), std::make_move_iterator(direct.begin()),
                                        std::make_move_iterator(direct.end()));
        }
      }
      for (const auto &r : listing) emit(r, catalog->current() ? "" : " · cached");
    }
    if (tableValued) {
      if (dialect == Dialect::PostgreSQL && !procedure &&
          (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == "pg_catalog")))
        for (const auto &builtin : builtinOperators({dialect, options.language.extension})) {
          if (!builtin.nativeTableResult) continue;
          const auto name = spelling(canonicalIdentifier(dialect, builtin.name, false), quotedPrefix);
          call(builtin.name, name, "native function returning named fields", CompletionKind::Function, 120);
        }
      if (dialect == Dialect::Oracle && qualifier.empty() && !quotedPrefix)
        call("TABLE", "TABLE", "Oracle collection row source", CompletionKind::Function, 120);
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
          options.language.postgresAtLeast(17) && qualifier.empty() && !quotedPrefix)
        call("JSON_TABLE", "JSON_TABLE", "PostgreSQL SQL/JSON row source", CompletionKind::Function, 120);
      if (dialect == Dialect::SQLServer && qualifier.empty() && !quotedPrefix)
        for (const auto kind : {SqlServerRowFunction::OpenJson, SqlServerRowFunction::StringSplit,
                                SqlServerRowFunction::GenerateSeries, SqlServerRowFunction::ContainsTable,
                                SqlServerRowFunction::FreeTextTable}) {
          if (sqlServerRowFunctionStatus(kind, options.language) != FeatureStatus::Available) continue;
          const std::string name(sqlServerRowFunctionName(kind));
          call(name, name, "SQL Server table-valued function", CompletionKind::Function, 115);
        }
      return;
    }
    const bool nativeScope=dialect==Dialect::PostgreSQL && qualifier.size()==1 && qualifier.front()=="pg_catalog";
    if (procedure || site == Invocation::ExecuteScalar || (!qualifier.empty() && !nativeScope)) return;
    const bool db2Olap = dialect == Dialect::Db2 && site == Invocation::Expression &&
                         !quotedPrefix && !parameterPrefix && db2OlapSite();
    const bool historicalTransaction = cockroachTransactionTimestampSite();
    for (const auto &builtin:builtinOperators({dialect, options.language.extension})) {
      if (isDorisGrammar(builtin.nativeProfile) && detail::dorisCollectionFunction(builtin.name) &&
          (!qualifier.empty() || quotedPrefix ||
           (builtin.name == "STRUCT_ELEMENT" && detail::dorisStructElementRemoved(options.language))))
        continue;
      if (historicalTransaction && (builtin.name == "WITH_MIN_TIMESTAMP" || builtin.name == "WITH_MAX_STALENESS"))
        continue;
      if (dialect == Dialect::PostgreSQL && builtin.name == "DATE_BIN" && !options.language.postgresAtLeast(14))
        continue;
      if (dialect == Dialect::PostgreSQL && builtin.name == "RANDOM_NORMAL" &&
          (!usesCoreSqlGrammar(options.language.extension) || !options.language.postgresAtLeast(16))) continue;
      if (dialect == Dialect::SQLServer) {
        if (extremumName(builtin.name) && (quotedPrefix || !options.language.sqlServerAtLeast(16))) continue;
        if (const auto *jsonScalar = sqlServerJsonScalar(builtin.name);
            jsonScalar && (quotedPrefix || featureStatus(dialect, options.language, jsonScalar->feature) != FeatureStatus::Available))
          continue;
        if (sqlServerConstructor(builtin.name) && (quotedPrefix || !options.language.sqlServerAtLeast(11)))
          continue;
        if (const auto *fn = sqlServerDateFunction(builtin.name);
            fn && (quotedPrefix || !options.language.sqlServerAtLeast(fn->since))) continue;
        if (builtin.name == "ISNULL" && quotedPrefix) continue;
        if ((builtin.name == "IIF" || builtin.name == "CHOOSE") && (quotedPrefix || options.language.extension != SqlExtension::None ||
            !options.language.sqlServerAtLeast(11))) continue;
        if (builtin.name == "STRING_AGG" && (quotedPrefix ||
            featureStatus(dialect, options.language, SqlFeature::SqlServerStringAgg) != FeatureStatus::Available))
          continue;
        const auto json = sqlServerJsonSyntax(builtin.name);
        if (json && featureStatus(dialect, options.language, json->feature) != FeatureStatus::Available)
          continue;
        if ((sqlServerApproxPercentile(builtin.name) && (quotedPrefix ||
             featureStatus(dialect, options.language, SqlFeature::SqlServerApproxPercentiles) != FeatureStatus::Available)) ||
            (sqlServerExactPercentile(builtin.name) && (quotedPrefix ||
             featureStatus(dialect, options.language, SqlFeature::SqlServerExactPercentiles) != FeatureStatus::Available)))
          continue;
      }
      if (mySqlJsonAggregate({dialect, options.language.extension}, builtin.name) &&
          (quotedPrefix || !mySqlJsonAggregateAvailable(dialect, options.language))) continue;
      if (const auto *fn = mySqlJsonFunction({dialect, options.language.extension}, builtin.name);
          fn && (quotedPrefix || !fn->available(dialect, options.language))) continue;
      if (dialect == Dialect::MySQL && builtin.name == "JSON_VALUE" && !options.language.mySqlAtLeast(8, 0, 21))
        continue;
      if (dialect == Dialect::SQLServer && (builtin.name == "CONTAINS" || builtin.name == "FREETEXT")) {
        auto i = before.size();
        while (i && isSymbol(before[i - 1], "(")) --i;
        const bool condition = i && (wordAt(before, i - 1, "WHERE") || wordAt(before, i - 1, "HAVING") ||
            wordAt(before, i - 1, "ON") || wordAt(before, i - 1, "WHEN") ||
            wordAt(before, i - 1, "AND") || wordAt(before, i - 1, "OR") || wordAt(before, i - 1, "NOT"));
        if (condition && site == Invocation::Expression && qualifier.empty() && !quotedPrefix)
          call(builtin.name, builtin.name, "SQL Server full-text predicate", CompletionKind::Function, 85);
        continue;
      }
      if (handlerRead && builtin.kind != RoutineKind::Scalar) continue;
      if (trigger != (builtin.kind == RoutineKind::TriggerFunction) ||
          eventTrigger != (builtin.kind == RoutineKind::EventTriggerFunction)) continue;
      if (indexExpression &&
          (builtin.kind != RoutineKind::Scalar || builtin.volatility == FunctionVolatility::Stable ||
           builtin.volatility == FunctionVolatility::Volatile)) continue;
      // Catalog routines and ordered-set names use identifier spelling.
      // Plain built-in templates would discard an explicit identifier quote.
      if (quotedPrefix && !builtin.requiresWithinGroup) continue;
      if (dialect == Dialect::Db2 && builtin.kind == RoutineKind::Window) {
        if (!db2Olap) continue;
        if (opened || !options.snippets) {
          call(builtin.name, builtin.name, "Db2 OLAP", CompletionKind::Function, 35);
        } else {
          const bool ordered = db2WindowRequiresOrder(builtin.name);
          const auto insertion = builtin.name + (builtin.minArguments == 2 ? "(, 1)" : "()") +
                                 (ordered ? " OVER (ORDER BY )" : " OVER ()");
          add(builtin.name, insertion, "Db2 OLAP", CompletionKind::Function, 35,
              builtin.minArguments ? builtin.name.size() + 1 : insertion.size() - 1);
        }
        continue;
      }
      if (builtin.requiresWithinGroup) {
        const auto name=spelling(canonicalIdentifier(dialect,builtin.name,false),quotedPrefix);
        const bool mode=builtin.name=="MODE";
        const auto lead=name+(mode?"(":"(0.5")+") WITHIN GROUP (ORDER BY ";
        const bool analytic = dialect == Dialect::SQLServer && sqlServerExactPercentile(builtin.name);
        add(builtin.name,opened ? name : lead + (analytic ? ") OVER ()" : ")"),
            analytic ? "SQL Server analytic percentile" :
            dialect == Dialect::SQLServer ? "SQL Server approximate percentile" : "PostgreSQL ordered-set aggregate",
            CompletionKind::Function,75,opened?name.size():mode?lead.size():name.size()+1,
            !opened && !mode?3:0);
      } else if (qualifier.empty() || builtin.nativeProfile != SqlExtension::None ||
                 (nativeScope && options.language.extension == SqlExtension::None &&
                  postgresCalendarFunction(builtin.name))) {
        static const std::set<std::string> valueKeywords{
            "CURRENT_DATE","CURRENT_TIME","CURRENT_TIMESTAMP","CURRENT_USER","SESSION_USER","SYSTEM_USER",
            "CURRENT_CATALOG","CURRENT_ROLE","CURRENT_SCHEMA","USER","LOCALTIME","LOCALTIMESTAMP","SYSDATE","SYSTIMESTAMP",
            "SESSIONTIMEZONE","DBTIMEZONE"};
        const bool bare=valueKeywords.count(builtin.name) &&
            (!mysql(dialect) || builtin.name!="SYSDATE");
        if (dialect == Dialect::SQLServer &&
            (builtin.name == "CONVERT" || builtin.name == "TRY_CONVERT" || builtin.name == "TRY_CAST")) {
          const auto args = builtin.name == "TRY_CAST" ? "(expression AS data_type)" :
                                                       "(data_type, expression [, style])";
          call(builtin.name, builtin.name, builtin.name + args, CompletionKind::Function, 15);
        } else if (bare)
          add(builtin.name,builtin.name,"SQL value keyword",CompletionKind::Function,15);
        else {
          const auto profile = builtin.nativeProfile == SqlExtension::None ? dialectName(dialect) :
              dialectProfileName({dialect, builtin.nativeProfile});
          call(builtin.name, builtin.name, "built-in · " + std::string(profile) + " · " + routineKindName(builtin.kind),
               CompletionKind::Function, 15);
        }
      }
    }
  }

  void grammarKeyword(const std::string &word, const char *detail, int priority) {
    // Transform grammar words at their source. Some catalog names and
    // context-sensitive values also use the Keyword icon and must stay exact.
    auto insert = word;
    const bool phrase = std::all_of(word.begin(), word.end(), [](char ch) {
      return (ch >= 'A' && ch <= 'Z') || ch == ' ' || ch == '_';
    });
    if (phrase && options.keywordCase != KeywordCase::Upper) {
      const bool preserve = options.keywordCase == KeywordCase::Preserve;
      const bool typed = preserve && !prefix.empty() && word.rfind(fold(prefix), 0) == 0;
      if (!preserve || (typed && prefix != fold(prefix)))
        for (auto &ch : insert)
          if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
      if (typed) insert.replace(0, prefix.size(), prefix);
    }
    add(word, insert, detail, CompletionKind::Keyword, priority);
  }

  void keywords() {
    if (sqlServerOutput || (expect == Expect::Relation && nameSite.kind == NameCompletionKind::LockRelation))
      return;
    if (expect == Expect::CursorName || expect == Expect::ScalarVariable ||
        expect == Expect::CursorUpdateColumn || expect == Expect::JoinedUpdateColumn)
      return;
    if (expect == Expect::VariableTarget) {
      for (const auto &word:keywordChoices)
        grammarKeyword(word, "clause keyword", 150);
      if (dialect == Dialect::PostgreSQL && !before.empty() && fold(before.back().value) == "INTO")
        add("STRICT", "STRICT", "exactly one result row", CompletionKind::Keyword, 110);
      return;
    }
    if(expect==Expect::FixedKeywords || expect==Expect::SelectContinuation) {
      int priority=150;
      for(const auto &word:keywordChoices) {
        grammarKeyword(word, "clause keyword", priority);
        if(expect==Expect::SelectContinuation) --priority;
      }
      return;
    }
    if (expect==Expect::InspectionKeyword) {
      for (const auto &word : inspectionWords) grammarKeyword(word, "inspection keyword", 130);
      return;
    }
    if(expect==Expect::ExecuteModule || expect==Expect::TriggerFunction || expect==Expect::CatalogObject || expect==Expect::ObjectDeclaration || expect==Expect::WriteColumn || expect==Expect::ReferenceColumn || expect==Expect::ColumnList || expect==Expect::JoinColumn || expect==Expect::OutputColumn)return;
    if (!qualifier.empty() || parameterPrefix || quotedPrefix)
      return;
    const auto &version = options.language.nativeProductVersion;
    if (dialect == Dialect::HsqlDb && expect == Expect::Expression && (!version || version->couldMeet(2, 5)))
      add("PERIOD", "PERIOD", "HyperSQL period predicate", CompletionKind::Keyword, 85);
    std::vector<std::string> words = {
        "SELECT",      "FROM",       "WHERE",      "JOIN",        "LEFT JOIN",
        "RIGHT JOIN",  "INNER JOIN", "CROSS JOIN", "ON",          "AS",
        "GROUP BY",    "HAVING",     "ORDER BY",   "ASC",         "DESC",
        "AND",         "OR",         "NOT",        "NULL",        "IS NULL",
        "IS NOT NULL", "IN",         "EXISTS",     "BETWEEN",     "LIKE",
        "DISTINCT",    "UNION",      "UNION ALL",  "WITH",        "CASE",
        "WHEN",        "THEN",       "ELSE",       "END",         "INSERT INTO",
        "VALUES",      "UPDATE",     "SET",        "DELETE FROM", "CREATE",
        "ALTER",       "DROP",       "TABLE",      "VIEW",        "INDEX",
        "FUNCTION",    "PROCEDURE",  "TRIGGER",    "PRIMARY KEY", "FOREIGN KEY",
        "REFERENCES",  "CHECK",      "UNIQUE",     "NOT NULL",    "DEFAULT",
        "BEGIN",       "RETURN",     "DECLARE",    "IF",          "WHILE",
        "COMMIT",      "ROLLBACK"};
    if (expect == Expect::Expression)
      words.erase(std::remove(words.begin(), words.end(), "WITH"), words.end());
    if (routineSite.mysqlAssignmentDefault == RoutineCompletionSite::AssignmentDefault::Unavailable)
      words.erase(std::remove(words.begin(), words.end(), "DEFAULT"), words.end());
    if (cursorQuery && cursorQuery->kind == StatementKind::Select && !prefix.empty()) {
      const auto oracleModern = featureStatus(dialect, options.language, SqlFeature::OracleModernSetOperators);
      const bool mysqlSupportsSet =
          featureStatus(dialect, options.language, SqlFeature::MySqlIntersectExcept) != FeatureStatus::RequiresNewerVersion;
      if (mysqlSupportsSet) {
        words.emplace_back("INTERSECT");
        if (dialect != Dialect::Oracle || oracleModern == FeatureStatus::Available) words.emplace_back("EXCEPT");
      }
      if (dialect == Dialect::Oracle || dialect == Dialect::OceanBase || dialect == Dialect::H2)
        words.emplace_back("MINUS");
    }
    if (mysql(dialect) || dialect == Dialect::PostgreSQL ||
        dialect == Dialect::SQLite || dialect == Dialect::H2) {
      words.push_back("LIMIT");
      words.push_back("OFFSET");
    }
    if (dialect == Dialect::PostgreSQL)
      for (auto w : {"RETURNING", "ON CONFLICT", "MATERIALIZED VIEW", "LATERAL",
                     "ILIKE", "NOT ILIKE", "IS DISTINCT FROM",
                     "IS NOT DISTINCT FROM", "LANGUAGE plpgsql", "ELSIF"})
        words.push_back(w);
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
      words.insert(words.end(), {"SIMILAR TO", "NOT SIMILAR TO"});
    if (mysql(dialect) && options.language.extension == SqlExtension::None && expect == Expect::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix && !prefix.empty() && prefix.front() == '_') {
      const auto next = nextCompletionToken();
      const bool literalFollows = next != tokens.end() &&
          (next->kind == TokenKind::String || next->kind == TokenKind::BinaryLiteral);
      for (const auto charset : mySqlLiteralCharsets) {
        const std::string introducer = "_" + std::string(charset);
        add(introducer, literalFollows ? introducer : introducer + "''", "character-set introducer", CompletionKind::Keyword,
            130, introducer.size() + (literalFollows ? 0 : 1));
      }
    }
    if (dialect==Dialect::PostgreSQL && expect==Expect::Expression)
      add("ARRAY","ARRAY[","array constructor",CompletionKind::Keyword,95);
    if ((dialect == Dialect::MySQL || dialect == Dialect::MariaDB) && !routineHeader &&
        expect == Expect::Statement) {
      add("LOCK TABLES", "LOCK TABLES ", "acquire session table locks", CompletionKind::Keyword, 125);
      add("UNLOCK TABLES", "UNLOCK TABLES;", "release session table locks", CompletionKind::Keyword, 125);
      add("HANDLER", "HANDLER ", "open, read or close a table handler in this session", CompletionKind::Keyword, 125);
    }
    if (dialect == Dialect::PostgreSQL && routineHeader && expect == Expect::Statement) {
      add("FOREACH", "FOREACH ", "iterate over an array in PL/pgSQL", CompletionKind::Keyword, 125);
      add("RAISE", "RAISE ", "report a message or error in PL/pgSQL", CompletionKind::Keyword, 125);
      add("ASSERT", "ASSERT ", "check a PL/pgSQL condition", CompletionKind::Keyword, 125);
    }
    if (dialect == Dialect::Oracle)
      for (auto w :
           {"DUAL", "CONNECT BY", "START WITH", "ROWNUM", "ROWID",
            "ELSIF", "EXCEPTION", "LOOP", "AUTHID CURRENT_USER"})
        words.push_back(w);
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
        routineHeader && expect == Expect::Statement)
      add("FORALL", "FORALL ", "bulk PL/SQL statement", CompletionKind::Keyword, 130);
    if ((dialect == Dialect::Oracle || dialect == Dialect::Exasol) && expect == Expect::Expression) {
      const auto trailing = [&](std::size_t offset, std::string_view word) {
        return before.size() > offset && before[before.size() - offset - 1].kind == TokenKind::Word &&
               fold(before[before.size() - offset - 1].value) == word;
      };
      const bool connectStart = trailing(0, "BY") && trailing(1, "CONNECT");
      if (connectStart) words.insert(words.end(), {"NOCYCLE", "PRIOR", "LEVEL"});
      if (trailing(0, "NOCYCLE") && trailing(1, "BY") && trailing(2, "CONNECT"))
        words.insert(words.end(), {"PRIOR", "LEVEL"});
      if (cursorQuery && cursorQuery->hierarchy && cursorQuery->hierarchy->connectBy) {
        const auto &tree = *cursorQuery->hierarchy;
        const auto inside = [&](SourceRange range) {
          return range.end && result.replacement.begin >= range.begin && result.replacement.begin < range.end;
        };
        words.push_back("LEVEL");
        if (!inside(tree.startWithRange)) words.push_back("PRIOR");
        if (!inside(tree.startWithRange) && !inside(tree.connectByRange)) {
          words.push_back("CONNECT_BY_ROOT");
          words.push_back("CONNECT_BY_ISLEAF");
          if (tree.noCycle) words.push_back("CONNECT_BY_ISCYCLE");
        }
      }
    }
    if (dialect == Dialect::H2) {
      words.insert(words.end(), {"FETCH FIRST", "ILIKE"});
      const auto mode = options.language.extension;
      if (h2MySqlFamilyMode(mode)) {
        words.emplace_back("REPLACE INTO");
        words.emplace_back("INSERT IGNORE INTO");
      }
      if (supportsH2ModeFeature(mode, H2ModeFeature::SelectTop)) words.emplace_back("TOP");
      if (supportsH2ModeFeature(mode, H2ModeFeature::Minus)) words.emplace_back("MINUS");
    }
    if (dialect == Dialect::SQLServer)
      for (auto w : {"TOP", "OUTPUT", "GO", "MERGE", "CROSS APPLY",
                     "OUTER APPLY", "TRY", "CATCH", "EXEC"})
        words.push_back(w);
    if (mysql(dialect))
      for (auto w : {"AUTO_INCREMENT", "ENGINE", "DELIMITER", "ELSEIF", "LEAVE",
                     "LOOP", "CALL"})
        words.push_back(w);
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)
      for(auto w:{"GROUPING SETS","ROLLUP","CUBE"})words.push_back(w);
    if(mysql(dialect))words.push_back("WITH ROLLUP");
    if (expect == Expect::Statement) {
      words={"SELECT","INSERT INTO","UPDATE","DELETE FROM","CREATE","ALTER","DROP",
             "WITH","BEGIN","COMMIT","ROLLBACK","TRUNCATE","SET"};
      if (!routineHeader && names.olapCatalogs) {
        words.push_back("USE");
        words.push_back(options.language.extension == SqlExtension::StarRocks ? "SET CATALOG" : "SWITCH");
      }
      if (dialect == Dialect::Oracle)
        words.insert(words.end(), {"SAVEPOINT", "ROLLBACK TO", "SET TRANSACTION"});
      if (dialect == Dialect::Informix) {
        words.insert(words.end(), {"DATABASE", "CLOSE DATABASE", "BEGIN WORK"});
        if (names.informixDatabaseScope == InformixDatabaseScope::Closed)
          words = {"DATABASE", "CREATE DATABASE", "DROP DATABASE"};
      }
      if (dialect == Dialect::Db2)
        words.insert(words.end(), {"VALUES", "SET SCHEMA", "SET PATH", "SET CURRENT ISOLATION",
                                  "LOCK TABLE", "SET CURRENT LOCK TIMEOUT", "EXPLAIN", "MERGE INTO"});
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::SQLServer ||
          dialect == Dialect::MySQL || dialect == Dialect::MariaDB)
        words.insert(words.end(), {"GRANT", "REVOKE"});
      if (dialect == Dialect::Trino) {
        words = {"SELECT", "WITH", "VALUES", "TABLE", "INSERT INTO", "DELETE FROM", "CREATE TABLE", "CREATE VIEW",
                 "ALTER TABLE", "DROP", "EXPLAIN", "SHOW", "DESCRIBE", "USE", "SET SESSION", "RESET SESSION", "SET PATH", "SET ROLE",
                 "PREPARE", "EXECUTE", "DEALLOCATE PREPARE", "CREATE MATERIALIZED VIEW",
                 "REFRESH MATERIALIZED VIEW", "DROP MATERIALIZED VIEW"};
        if (options.language.extension != SqlExtension::PrestoSql) words.insert(words.end(), {"UPDATE", "MERGE INTO"});
        if (featureStatus(dialect, options.language, SqlFeature::TrinoRenameMaterializedView) == FeatureStatus::Available)
          words.push_back("ALTER MATERIALIZED VIEW");
        if (featureStatus(dialect, options.language, SqlFeature::TrinoExecuteImmediate) == FeatureStatus::Available)
          words.push_back("EXECUTE IMMEDIATE");
        if (featureStatus(dialect, options.language, SqlFeature::TrinoSetTimeZone) == FeatureStatus::Available)
          words.push_back("SET TIME ZONE");
      }
      if (dialect == Dialect::Firebird) {
        words = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "UPDATE OR INSERT INTO", "DELETE FROM",
                 "CREATE TABLE", "CREATE VIEW", "CREATE INDEX", "CREATE SEQUENCE", "ALTER TABLE",
                 "DROP", "COMMIT", "ROLLBACK", "CREATE FUNCTION", "CREATE PROCEDURE", "EXECUTE BLOCK", "EXECUTE PROCEDURE",
                 "CREATE TRIGGER", "ALTER TRIGGER", "DROP TRIGGER"};
        if (routineHeader) {
          words = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "UPDATE OR INSERT INTO", "DELETE FROM",
                   "MERGE INTO", "BEGIN", "EXIT", "FOR SELECT", "FOR WITH", "WHILE", "IF", "OPEN", "FETCH", "CLOSE",
                   "EXCEPTION", "WHEN", "IN AUTONOMOUS TRANSACTION DO", "EXECUTE PROCEDURE",
                   "EXECUTE STATEMENT", "FOR EXECUTE STATEMENT"};
          if (routine.ast.firebirdModule && !routine.ast.firebirdModule->outputs.empty()) words.push_back("SUSPEND");
        }
        if (featureStatus(dialect, options.language, SqlFeature::FirebirdSessionManagement) == FeatureStatus::Available)
          words.insert(words.end(), {"SET DECFLOAT ROUND", "SET DECFLOAT TRAPS TO", "SET TIME ZONE", "ALTER SESSION RESET"});
      }
      if (dialect == Dialect::SQLServer) words.push_back("DENY");
      if (!routineHeader && (dialect == Dialect::MySQL || dialect == Dialect::MariaDB))
        words.push_back("SIGNAL");
      if (!routineHeader && dialect == Dialect::MySQL) words.push_back("LOAD DATA");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlDo))
        words.push_back("DO");
      if (mysql(dialect) || dialect == Dialect::SQLite) words.push_back("REPLACE INTO");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachUpsert))
        words.push_back("UPSERT INTO");
      if (dialect == Dialect::SQLite)
        for (auto word : {"VACUUM", "ANALYZE", "REINDEX", "PRAGMA"}) words.push_back(word);
      if (dialect == Dialect::Oracle || (dialect == Dialect::PostgreSQL &&
                                       options.language.extension == SqlExtension::None))
        words.push_back("LOCK TABLE");
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
        words.insert(words.end(), {"CREATE POLICY", "ALTER POLICY", "DROP POLICY"});
      if (!routineHeader && dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None)
        words.insert(words.end(), {"ANALYZE", "CHECKPOINT", "CLUSTER"});
      if (dialect!=Dialect::SQLite && dialect!=Dialect::TiDB && dialect!=Dialect::Firebird)
        words.push_back(dialect==Dialect::SQLServer?"EXEC":"CALL");
      if (dialect == Dialect::TiDB)
        words.insert(words.end(), {"ADMIN SHOW DDL", "RECOVER TABLE", "FLASHBACK TABLE", "FLASHBACK DATABASE"});
      if (featureStatus(dialect, options.language, SqlFeature::TiDbIndexAdvisor) == FeatureStatus::Available)
        words.push_back("RECOMMEND INDEX");
      if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None)
        words.push_back("MERGE INTO");
      if (options.language.extension == SqlExtension::StarRocks)
        words.insert(words.end(), {"CREATE MATERIALIZED VIEW", "ALTER MATERIALIZED VIEW",
                                   "REFRESH EXTERNAL TABLE",
                                   "REFRESH MATERIALIZED VIEW", "CANCEL REFRESH MATERIALIZED VIEW",
                                   "DROP MATERIALIZED VIEW", "SHOW MATERIALIZED VIEWS",
                                   "SHOW ALTER MATERIALIZED VIEW", "SHOW CREATE MATERIALIZED VIEW"});
      if (isDorisGrammar(options.language.extension))
        words.insert(words.end(), {"REFRESH TABLE", "REFRESH DATABASE", "REFRESH CATALOG",
                                   "BUILD INDEX", "CANCEL BUILD INDEX ON", "SHOW BUILD INDEX"});
      if (detail::dorisPolicyAvailable(options.language, InspectionKind::DorisAnalyzers))
        words.insert(words.end(), {"CREATE INVERTED INDEX", "DROP INVERTED INDEX", "SHOW INVERTED INDEX"});
      if (dialect == Dialect::H2) words.insert(words.end(), {"MERGE INTO", "EXPLAIN"});
      if (mysql(dialect)) for(auto word:{"DELIMITER","SHOW","DESCRIBE","EXPLAIN"}) words.push_back(word);
      if ((dialect == Dialect::MySQL || (dialect == Dialect::SQLServer && !routineHeader)) &&
          options.language.extension == SqlExtension::None)
        words.push_back("USE");
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension)) {
        words.insert(words.end(), {"EXPLAIN", "LISTEN", "NOTIFY", "UNLISTEN", "REINDEX"});
        if (!routineHeader &&
            featureStatus(dialect, options.language, SqlFeature::PostgresRepack) == FeatureStatus::Available)
          words.push_back("REPACK");
        if (!routineHeader &&
            featureStatus(dialect, options.language, SqlFeature::PostgresWalWait) == FeatureStatus::Available)
          words.push_back("WAIT FOR LSN");
        if (!routineHeader && options.language.extension == SqlExtension::None)
          words.insert(words.end(), {"CREATE VIEW", "CREATE OR REPLACE VIEW", "CREATE RECURSIVE VIEW",
                                     "CREATE TEMP VIEW", "ALTER VIEW", "DROP VIEW"});
        if (!routineHeader)
          words.insert(words.end(), {"REFRESH MATERIALIZED VIEW", "CREATE EXTENSION", "ALTER EXTENSION", "DROP EXTENSION"});
        if (!routineHeader)
          for (auto word : {"PREPARE", "EXECUTE", "DEALLOCATE", "DECLARE", "FETCH", "MOVE", "CLOSE"})
            words.push_back(word);
      }
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        words.push_back("TABLE");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL ||
          dialect == Dialect::SQLite || dialect == Dialect::H2)
        words.push_back("VALUES");
      if (dialect == Dialect::SQLServer) {
        words.insert(words.end(), {"OPEN", "FETCH", "CLOSE", "DEALLOCATE"});
        if (!routineHeader || !routine.ast.function) words.push_back("PRINT");
      }
      if (dialect==Dialect::SQLServer || (routineHeader && dialect!=Dialect::Firebird)) words.push_back("DECLARE");
      if (routineHeader) {
        words.push_back("WHILE");
        if (dialect != Dialect::Firebird || routine.ast.function) words.push_back("RETURN");
        if (routine.ast.firebirdModule && !routine.ast.firebirdModule->outputs.empty()) words.push_back("SUSPEND");
        if (routine.ast.firebirdModule) {
          words.push_back("EXIT");
          if (routine.ast.cursors.size() > 1) words.insert(words.end(), {"OPEN", "FETCH", "CLOSE"});
        }
        if (dialect != Dialect::SQLServer && routineSite.statement)
          ifStatementCompletion();
        else
          words.push_back("IF");
        if (routineSite.closingKeyword)
          endRoutineBlockCompletion(*routineSite.closingKeyword, false);
        else
          words.push_back("END");
        if (mysql(dialect)) {
          for (auto word : {"LOOP", "REPEAT", "LEAVE", "ITERATE", "SIGNAL", "RESIGNAL", "GET DIAGNOSTICS"})
            words.push_back(word);
          if (!routine.ast.function && (dialect==Dialect::MySQL || dialect==Dialect::MariaDB))
            for (auto word:{"PREPARE","EXECUTE","DEALLOCATE PREPARE"}) words.push_back(word);
          if (visibleRoutineScope())
            for (auto word : {"OPEN", "FETCH", "CLOSE"}) words.push_back(word);
        }
        else if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle)
          for (auto word : {"FOR", "LOOP", "EXIT WHEN", "CONTINUE WHEN"}) words.push_back(word);
        if (dialect == Dialect::Oracle && visibleRoutineScope())
          for (auto word : {"OPEN", "FETCH", "CLOSE"}) words.push_back(word);
        if (dialect == Dialect::PostgreSQL) {
          words.push_back("GET DIAGNOSTICS");
          for (auto word : {"OPEN", "FETCH", "MOVE", "CLOSE"}) words.push_back(word);
        }
      }
    }
    if (expect == Expect::QueryStart) {
      words={"SELECT","WITH"};
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        words.push_back("TABLE");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL ||
          dialect == Dialect::SQLite || dialect == Dialect::H2)
        words.push_back("VALUES");
    }
    if ((expect == Expect::Statement || expect == Expect::QueryStart) &&
        options.language.extension == SqlExtension::DuckDb)
      words.push_back("FROM");
    if (before.size() >= 2 && wordAt(before, before.size() - 2, "GROUP") &&
        wordAt(before, before.size() - 1, "BY")) {
      const auto grouping = featureStatus(dialect, options.language, SqlFeature::PostgresGroupingQuantifier);
      if (grouping == FeatureStatus::Available) {
        add("ALL", "ALL ", "retain duplicate grouping sets", CompletionKind::Keyword, 145);
        add("DISTINCT", "DISTINCT ", "remove duplicate grouping sets", CompletionKind::Keyword, 145);
      } else if (featureStatus(dialect, options.language, SqlFeature::OracleGroupingAll) == FeatureStatus::Available) {
        add("ALL", "ALL", "derive grouping keys from eligible SELECT expressions", CompletionKind::Keyword, 145);
      } else if (options.language.extension == SqlExtension::ClickHouse ||
                 options.language.extension == SqlExtension::DuckDb) {
        words.push_back("ALL");
      }
      words.erase(std::remove(words.begin(), words.end(), "DISTINCT"), words.end());
    }
    if (expect == Expect::CreateObject) {
      words={"TABLE","VIEW","INDEX"};
      if (options.language.extension == SqlExtension::Dameng)
        words.insert(words.end(), {"SPATIAL INDEX", "BITMAP INDEX"});
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex)) {
        words.push_back("FULLTEXT INDEX");
        words.push_back("SPATIAL INDEX");
      }
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody))
        words.insert(words.end(), {"FUNCTION", "PROCEDURE", "TRIGGER"});
      else if (dialect == Dialect::SQLite)
        words.push_back("TRIGGER");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::DuckDbMacros))
        words.insert(words.end(), {"MACRO", "FUNCTION"});
      if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB) words.push_back("EVENT");
      if(dialect!=Dialect::SQLite) words.push_back("SCHEMA");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseTableGroup))
        words.push_back("TABLEGROUP");
      if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)words.push_back("DATABASE");
      if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)for(auto w:{"SEQUENCE","TYPE"})words.push_back(w);
      if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)words.push_back("MATERIALIZED VIEW");
      if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
          !before.empty() && wordAt(before, before.size() - 1, "CREATE"))
        words.insert(words.end(), {"OR REPLACE VIEW", "TEMP VIEW", "TEMPORARY VIEW", "RECURSIVE VIEW"});
      if(dialect==Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
        words.push_back("EXTENSION");
      if(dialect==Dialect::Oracle || dialect==Dialect::SQLServer)words.push_back("SYNONYM");
      if(dialect==Dialect::Oracle)words.push_back("PACKAGE");
      if(mysql(dialect) && dialect!=Dialect::TiDB)words.push_back("EVENT");
      if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB)
        words.insert(words.end(),{"ALGORITHM","DEFINER","SQL SECURITY"});
    }
    if (!caseFrames.empty()) {
      words={"CASE","AND","OR","NOT","NULL","IS NULL","IS NOT NULL","IN","EXISTS","BETWEEN","LIKE","TRUE","FALSE"};
      if (dialect==Dialect::PostgreSQL) words.push_back("ILIKE");
    }
    if (expect == Expect::Expression && dialect == Dialect::Firebird && !quotedPrefix && qualifier.empty()) {
      if (!prefix.empty() && prefix.front() == '_')
        for (const auto *name : {"_ASCII", "_UTF8", "_ISO8859_1", "_UNICODE_FSS", "_OCTETS", "_NONE"})
          add(name, std::string(name) + " ", "Firebird literal character set", CompletionKind::Keyword, 115);
      if (routine.ast.firebirdModule)
        add("RDB$ERROR", "RDB$ERROR()", "Firebird exception details", CompletionKind::Function, 135, 10);
      for (const auto &value : firebirdContextVariables)
        if ((!value.psqlOnly || routine.ast.firebirdModule) && (!value.relationTriggerOnly ||
            (routine.ast.firebirdModule && routine.ast.firebirdModule->trigger &&
             !routine.ast.firebirdModule->trigger->databaseEvent)))
          add(std::string(value.name), std::string(value.name), "Firebird context variable", CompletionKind::Keyword, 134);
    }
    if (expect == Expect::Expression && options.language.extension == SqlExtension::CockroachDb &&
        !quotedPrefix && qualifier.empty()) {
      const bool hasParen = openingParenthesisFollows();
      add("ANNOTATE_TYPE", hasParen ? "ANNOTATE_TYPE" : "ANNOTATE_TYPE()", "CockroachDB 类型标注",
          CompletionKind::Function, 134, hasParen ? 13 : 14);
    }
    if (expect == Expect::Expression && dialect == Dialect::Db2 && !quotedPrefix && qualifier.empty())
      for (const auto &reg : db2Registers)
        add(std::string(reg.name), std::string(reg.name), "Db2 special register", CompletionKind::Keyword, 130);
    if (expect == Expect::Expression && dialect == Dialect::MariaDB && !quotedPrefix && qualifier.empty() &&
        featureStatus(dialect, options.language, SqlFeature::MariaDbSequences) == FeatureStatus::Available) {
      for (auto phrase : {"NEXT VALUE FOR", "PREVIOUS VALUE FOR"})
        add(phrase, std::string(phrase) + " ", "MariaDB sequence value", CompletionKind::Keyword, 135);
      for (auto function : {"NEXTVAL", "LASTVAL", "SETVAL"})
        add(function, std::string(function) + "()", "MariaDB sequence function", CompletionKind::Function, 135,
            std::char_traits<char>::length(function) + 1);
    }
    if (expect == Expect::Type) {
      words = {"INTEGER", "SMALLINT", "BIGINT", "DECIMAL",  "NUMERIC",
               "VARCHAR", "CHAR",     "DATE",   "TIMESTAMP"};
      if (mysql(dialect))
        for (auto w : {"INT", "TEXT", "DATETIME", "JSON", "DOUBLE", "BOOLEAN"})
          words.push_back(w);
      if (dialect == Dialect::PostgreSQL)
        for (auto w : {"TEXT", "JSONB", "JSON", "BOOLEAN", "UUID", "BYTEA",
                       "TIMESTAMPTZ"})
          words.push_back(w);
      if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::CockroachDb)
        words.insert(words.end(), {"STRING", "BYTES", "BLOB", "INT", "INT2", "INT4", "INT8", "INT64", "VECTOR"});
      if (isDorisGrammar(options.language.extension))
        words.insert(words.end(), {"LARGEINT", "TINYINT", "FLOAT", "STRING", "DATEV2", "DATETIMEV2", "DECIMALV3", "HLL", "BITMAP"});
      if (options.language.extension == SqlExtension::Redshift)
        words.insert(words.end(), {"SUPER", "VARBYTE", "VARBINARY", "BINARY VARYING"});
      if (dialect == Dialect::Db2)
        words.insert(words.end(), {"DECFLOAT", "REAL", "DOUBLE", "BOOLEAN", "TIME", "CLOB", "BLOB", "XML"});
      if (dialect == Dialect::Firebird) {
        words.insert(words.end(), {"FLOAT", "DOUBLE PRECISION", "BOOLEAN", "TIME", "BLOB"});
        if (featureStatus(dialect, options.language, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available)
          words.insert(words.end(), {"INT128", "DECFLOAT", "TIME WITH TIME ZONE", "TIMESTAMP WITH TIME ZONE"});
      }
      if (dialect == Dialect::Oracle)
        words = {"NUMBER",      "VARCHAR2",  "NVARCHAR2", "CHAR",
                 "DATE",        "TIMESTAMP", "CLOB",      "BLOB",
                 "PLS_INTEGER", "BOOLEAN"};
      if (options.language.extension == SqlExtension::Dameng)
        words.insert(words.end(), {"INTERVAL", "TIME", "DATETIME", "TIME WITH TIME ZONE", "DATETIME WITH TIME ZONE",
                                   "TIMESTAMP WITH TIME ZONE", "TIMESTAMP WITH LOCAL TIME ZONE"});
      if (dialect == Dialect::SQLServer)
        for (auto w : {"INT", "TINYINT", "FLOAT", "REAL", "NVARCHAR", "NCHAR", "BIT", "TIME",
                       "DATETIME", "DATETIME2", "SMALLDATETIME", "DATETIMEOFFSET", "BINARY",
                       "UNIQUEIDENTIFIER", "VARBINARY", "MONEY", "SMALLMONEY", "HIERARCHYID", "XML"})
          words.push_back(w);
      if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
          options.language.sqlServerAtLeast(17))
        words.push_back("JSON");
    }
    if (expect == Expect::Type && dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
        !prefix.empty() && !parameterPrefix && !quotedPrefix && qualifier.empty()) {
      for (const auto *name : {"vector", "halfvec", "sparsevec"})
        add(name, name, "pgvector extension type", CompletionKind::Type, 115);
    }
    if (expect == Expect::Type && castTypeSlot && isDorisGrammar(options.language.extension)) {
      dorisTypeSuggestions(0);
      return;
    }
    if(expect==Expect::Type && castTypeSlot && dialect==Dialect::MySQL)words=mysqlCastTypeNames();
    for (const auto &w : words) {
      if (expect == Expect::Type)
        add(w, w, "data type", CompletionKind::Type, 130);
      else
        grammarKeyword(w, "keyword", expect == Expect::Statement || expect == Expect::QueryStart
            ? (w=="SELECT"?180:w=="CREATE" || w=="RETURN"?140:120) : 40);
    }
  }
  bool cockroachTransactionTimestampSite() const {
    return options.language.extension == SqlExtension::CockroachDb &&
        (wordAt(before, 0, "BEGIN") || wordAt(before, 0, "START") ||
         (wordAt(before, 0, "SET") && wordAt(before, 1, "TRANSACTION")));
  }
  void projectionSnippet() {
    if (!options.snippets || expect != Expect::Expression || !prefix.empty() || quotedPrefix ||
        parameterPrefix || !result.metadataFresh || !cursorQuery ||
        cursorQuery->kind != StatementKind::Select || !projectionStart(before.size()) ||
        (qualifier.empty() && cursorQuery->tables.size() != 1)) return;
    const auto next = nextCompletionToken();
    if (next == tokens.end() || !projectionEnd(*next)) return;
    if (!projectionStar && !projectionMarker()) return;
    const bool expandStar = result.replacement.end != result.replacement.begin;
    if (expandStar && (result.replacement.end != result.replacement.begin + 1 ||
                       source[result.replacement.begin] != '*')) return;
    // Check the actual query block, before the candidate list deduplicates
    // aliases. A duplicate alias must not expand whichever source came first.
    const ModelTable *target = nullptr;
    std::string owner;
    for (const auto &relation : cursorQuery->tables) {
      stop();
      const auto &alias = relation.alias.empty() && !relation.name.empty() ? relation.name.back() : relation.alias;
      if (qualifier.size() == 1 && relationKey(alias) != relationKey(qualifier.front())) continue;
      if (qualifier.size() > 1 && !matchesTablePath(relation, alias, qualifier, qualifier.size())) continue;
      if (target || relation.pseudo || relation.rowVersion) return;
      target = &relation;
      owner = alias;
    }
    if (!target) return;
    const auto &table = target->definition;
    if (!table || !table->complete || !table->arityKnown || table->columns.size() > options.maxCatalogEntries) return;
    std::string separator = ", ";
    std::string aliasPrefix;
    if (qualifier.empty() && options.qualifyColumnsWithAlias && !target->alias.empty() &&
        !target->inferredFunctionAlias && !cursorQuery->mySqlQueryGroup)
      aliasPrefix = spelling(target->alias) + ".";
    if (!qualifier.empty()) {
      // Copy only identifier tokens. Leave comments, including line breaks
      // between a namespace and its table, at the original location.
      if (before.size() < 2 * qualifier.size()) return;
      for (auto i = before.size() - 2 * qualifier.size(); i < before.size(); i += 2) {
        if (!ident(before[i]) || !isSymbol(before[i + 1], ".")) return;
        const auto range = before[i].range;
        separator.append(source, range.begin, range.end - range.begin);
        separator += '.';
        if (separator.size() > 64 * 1024) return;
      }
    }
    std::set<std::string> seen;
    std::string list;
    for (const auto &column : table->columns) {
      stop();
      if (column.hidden) continue;
      if (column.name.empty() || !seen.insert(key(column.name)).second) return;
      if (!list.empty()) list += separator;
      list += aliasPrefix;
      list += spelling(column.name);
      if (list.size() > 64 * 1024) return;
    }
    if (!list.empty())
      add("展开全部字段", list, owner + " · " + std::to_string(seen.size()) + " columns",
          CompletionKind::Snippet, expandStar ? 165 : 140);
  }
  void groupingSnippet() {
    if (!options.snippets || expect != Expect::Expression || !cursorQuery ||
        cursorQuery->kind != StatementKind::Select || cursorQuery->groupBy.size() != 1 ||
        !cursorQuery->groupingSets.empty() || cursorQuery->groupByAll ||
        cursorQuery->projections.size() > options.maxCatalogEntries ||
        !prefix.empty() || quotedPrefix || parameterPrefix || !qualifier.empty() ||
        result.replacement.begin != result.replacement.end || before.size() < 2 ||
        !wordAt(before, before.size() - 2, "GROUP") || !wordAt(before, before.size() - 1, "BY"))
      return;
    const auto &query = *cursorQuery;
    const auto &slot = query.expressions.at(query.groupBy.front());
    if (slot.kind != ExprKind::Name || slot.name.size() != 1 ||
        slot.name.front() != canonicalIdentifier(dialect, marker, false)) return;

    // Use input columns, not output aliases or ordinals. All keys must be
    // known in this SELECT, without guessing how to group a computed value.
    std::set<std::pair<std::size_t, std::size_t>> seen;
    std::string list;
    for (const auto &projection : query.projections) {
      stop();
      const auto &expr = query.expressions.at(projection.expression);
      if (expr.window || projection.sqlServerAssignment) return;
      if (callKind(expr, dialect) == RoutineKind::Aggregate) continue;
      if (expr.kind != ExprKind::Name || expr.name.empty() || expr.localSymbol ||
          expr.outputColumn || expr.rowBinding || !expr.binding || expr.binding->scope != query.id) return;
      if (!seen.emplace(expr.binding->table, expr.binding->column).second) continue;
      if (!list.empty()) list += ", ";
      for (std::size_t i = 0; i < expr.name.size(); ++i) {
        if (i) list += '.';
        list += spelling(expr.name[i], i < expr.nameQuoted.size() && expr.nameQuoted[i]);
      }
      if (list.size() > 64 * 1024) return;
    }
    if (seen.size() > 1)
      add("按所选字段分组", list, std::to_string(seen.size()) + " 个分组字段", CompletionKind::Snippet, 155);
  }
  void postgresDistanceSnippet() {
    if (distanceKind == PostgresVectorKind::None || !distanceWidth || !prefix.empty() ||
        result.replacement.begin != result.replacement.end || expect != Expect::Expression) return;
    const auto size = *distanceWidth;
    if (!size) return;
    if (distanceKind == PostgresVectorKind::Sparse) {
      const auto value = "'{1:1}/" + std::to_string(size) + "'";
      add("sparsevec literal", value, "matching sparse vector dimension", CompletionKind::Snippet, 152, 2, 3);
    } else if (distanceKind == PostgresVectorKind::Bit && size <= 64) {
      const auto value = "B'1" + std::string(size - 1, '0') + "'";
      add("bit string", value, "matching bit width", CompletionKind::Snippet, 152, 2, size);
    } else if (distanceKind != PostgresVectorKind::Bit && size <= 16) {
      // A large embedding would obscure the editor. Offer only compact
      // literals and leave normal column and parameter completion active.
      std::string value = "'[1";
      for (std::uint64_t i = 1; i < size; ++i) value += ",0";
      value += "]'";
      add(distanceKind == PostgresVectorKind::Half ? "halfvec literal" : "vector literal",
          value, "matching vector dimension", CompletionKind::Snippet, 152, 2, value.size() - 4);
    }
  }
  void snippets() {
    projectionSnippet();
    groupingSnippet();
    if (!options.snippets || quotedPrefix || parameterPrefix ||
        !qualifier.empty())
      return;
    postgresDistanceSnippet();
    // Expand the exact abbreviation at a statement boundary only. Never
    // replace the remainder of a longer identifier or an existing SQL clause.
    if (expect == Expect::Statement && !routineHeader && fold(prefix) == "SF" &&
        cursor == result.replacement.end) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";"))
        add("SELECT * FROM", "SELECT * FROM table_name", "sf · select all columns",
            CompletionKind::Snippet, 170, 14, 10, result.replacement, "sf");
    }
    if (expect == Expect::Expression &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachHistoricalRead) &&
          before.size() >= 4 && wordAt(before, before.size() - 4, "AS") &&
          wordAt(before, before.size() - 3, "OF") && wordAt(before, before.size() - 2, "SYSTEM") &&
          wordAt(before, before.size() - 1, "TIME")) {
      add("follower_read_timestamp", "follower_read_timestamp()", "exact staleness follower read",
          CompletionKind::Function, 154);
      if (!cockroachTransactionTimestampSite()) {
        add("with_min_timestamp", "with_min_timestamp()", "bounded staleness starting at this timestamp",
            CompletionKind::Function, 153, 19);
        add("with_max_staleness", "with_max_staleness()", "bounded staleness up to this interval",
            CompletionKind::Function, 153, 19);
      }
    }
    if (expect == Expect::Expression && prefix.empty() && !before.empty()) {
      if (before.back().kind == TokenKind::Symbol &&
          hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresJsonOperators)) {
        const auto &spelling = before.back().value;
        if (const auto op = postgresJsonOperator(spelling)) {
          switch (op->right) {
          case PostgresOperatorOperand::KeyOrIndex:
            add("JSON array index", "0", "choose a zero-based array element", CompletionKind::Snippet, 149, 0, 1);
            [[fallthrough]];
          case PostgresOperatorOperand::Key:
            add("JSON key", "''", "choose a JSON object key", CompletionKind::Snippet, 150, 1);
            break;
          case PostgresOperatorOperand::Keys:
            if (spelling != "#-" || hasFeatureGrammar({dialect, options.language.extension},
                                                       SqlFeature::PostgresJsonMutationOperators))
              add("ARRAY of keys", "ARRAY['']", "supply JSON keys or path elements", CompletionKind::Snippet, 150, 7);
            break;
          case PostgresOperatorOperand::JsonPath:
            if (featureStatus(dialect, options.language, SqlFeature::PostgresJsonPathOperators) == FeatureStatus::Available &&
                (spelling == "@?" || (before.size() >= 4 && wordAt(before, before.size() - 2, "JSONB") &&
                                      isSymbol(before[before.size() - 3], "::"))))
              add("JSON path", "'$'", "supply a PostgreSQL JSON path", CompletionKind::Snippet, 150, 2);
            break;
          case PostgresOperatorOperand::Json:
            break; // The same operator can expect an array, range or other native type.
          }
        }
      }
      const auto word = [&](std::size_t previous) -> std::string {
        if (previous >= before.size()) return {};
        const auto &token = before[before.size()-1-previous];
        return token.kind == TokenKind::Word ? fold(token.value) : std::string{};
      };
      const auto last = word(0);
      if (last == "SELECT" ||
          ((last == "ALL" || last == "DISTINCT") && word(1) == "SELECT")) {
        const auto next = std::find_if(tokens.begin(), tokens.end(),
            [&](const Token &token) {
              return token.range.begin >= cursor && token.kind != TokenKind::Comment &&
                     token.kind != TokenKind::End;
            });
        if (next == tokens.end() || next->value == ")" || next->value == ";")
          add("* FROM", "* FROM table_name", "complete the projection and relation",
              CompletionKind::Snippet, 160, 7, 10);
        add("*", "*", "all columns", CompletionKind::Snippet, 150);
      }
    }
    if(expect==Expect::Expression && (mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)) {
      add("EXTRACT template","EXTRACT(YEAR FROM DATE '2000-01-01')","temporal field extraction",CompletionKind::Snippet,80,24,10);
      if(!mysql(dialect))add("INTERVAL literal","INTERVAL '1' DAY","typed interval literal",CompletionKind::Snippet,80,10,1);
      else add("DATE_ADD template","DATE_ADD(CURRENT_DATE, INTERVAL 1 DAY)","date arithmetic",CompletionKind::Snippet,80,32,1);
      for(const auto &entry:std::vector<std::pair<std::string,std::string>>{{"DATE","2000-01-01"},{"TIME","12:00:00"},{"TIMESTAMP","2000-01-01 12:00:00"}}) {
        if (dialect == Dialect::Oracle && entry.first == "TIME" && options.language.extension != SqlExtension::Dameng) continue;
        if (options.language.extension == SqlExtension::Dameng && entry.first == "TIMESTAMP")
          add("DATETIME literal", "DATETIME '" + entry.second + "'", "typed temporal literal",
              CompletionKind::Snippet, 80, 10, entry.second.size());
        add(entry.first+" literal",entry.first+" '"+entry.second+"'","typed temporal literal",CompletionKind::Snippet,80,entry.first.size()+2,entry.second.size());
      }
    }
    std::size_t create = std::string::npos;
    for (const auto &t : before)
      if (fold(t.value) == "CREATE")
        create = t.range.begin;
    const bool root = before.empty() || before.back().value == ";";
    if (!root && expect != Expect::CreateObject &&
        !(create != std::string::npos && before.back().range.begin == create))
      return;
    const bool replacingCreate = create != std::string::npos && !root;
    auto range = replacingCreate ? SourceRange{create, result.replacement.end}
                                 : result.replacement;
    auto item = [&](const std::string &kind, std::string body) {
      const auto text = "CREATE " + body;
      auto name = body.find("object_name");
      add((replacingCreate ? "" : "CREATE ") + kind, text,
          "object definition template", CompletionKind::Snippet, 100, 7 + name,
          std::string("object_name").size(), range);
    };
    item("TABLE",
         dialect == Dialect::Oracle
             ? "TABLE object_name (\n  id NUMBER(10, 0) PRIMARY KEY\n);"
             : "TABLE object_name (\n  id INTEGER PRIMARY KEY\n);");
    item("VIEW", "VIEW object_name AS\nSELECT column_name\nFROM table_name;");
    item("INDEX","INDEX object_name ON table_name (column_name);");
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::DuckDbMacros)) {
      item("MACRO", "MACRO object_name (p_value) AS p_value;");
      item("FUNCTION", "FUNCTION object_name (p_value) AS p_value;");
    }
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)
      item("SEQUENCE","SEQUENCE object_name START WITH 1 INCREMENT BY 1;");
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)
      item("MATERIALIZED VIEW","MATERIALIZED VIEW object_name AS\nSELECT column_name\nFROM table_name;");
    if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)
      item("DATABASE","DATABASE object_name;");
    if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)
      item("SCHEMA","SCHEMA object_name;");

    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseTableGroup)) {
      const bool sharding = featureStatus(dialect, options.language,
          SqlFeature::OceanBaseTableGroupSharding) == FeatureStatus::Available;
      item("TABLEGROUP", sharding ? "TABLEGROUP object_name SHARDING = 'NONE';"
                                 : "TABLEGROUP object_name;");
    }
    const bool routineBodies = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody);
    if (dialect == Dialect::PostgreSQL && routineBodies) {
      item("FUNCTION",
           "FUNCTION object_name(p_value INTEGER) RETURNS INTEGER\nLANGUAGE "
           "plpgsql AS $body$\nBEGIN\n  RETURN p_value;\nEND;\n$body$;");
      item("PROCEDURE", "PROCEDURE object_name(IN p_value INTEGER)\nLANGUAGE "
                        "plpgsql AS $body$\nBEGIN\n  NULL;\nEND;\n$body$;");
      item("TRIGGER", "TRIGGER object_name BEFORE INSERT ON table_name\nFOR "
                      "EACH ROW EXECUTE FUNCTION trigger_function();");
    } else if (mysql(dialect) && routineBodies) {
      item("FUNCTION", "FUNCTION object_name(p_value INTEGER) RETURNS "
                       "INTEGER\nDETERMINISTIC\nRETURN p_value;");
      item("PROCEDURE",
           "PROCEDURE object_name(IN p_value INTEGER)\nSELECT p_value;");
      item("TRIGGER", "TRIGGER object_name BEFORE INSERT ON table_name\nFOR "
                      "EACH ROW SET NEW.column_name = NEW.column_name;");
    } else if (dialect == Dialect::Oracle) {
      item("FUNCTION", "FUNCTION object_name(p_value NUMBER) RETURN "
                       "NUMBER\nAS\nBEGIN\n  RETURN p_value;\nEND;");
      item(
          "PROCEDURE",
          "PROCEDURE object_name(p_value IN NUMBER)\nAS\nBEGIN\n  NULL;\nEND;");
      item("TRIGGER", "TRIGGER object_name BEFORE INSERT ON table_name\nFOR "
                      "EACH ROW\nBEGIN\n  NULL;\nEND;");
    } else if (dialect == Dialect::SQLServer) {
      item("FUNCTION", "FUNCTION object_name(@p_value INTEGER) RETURNS "
                       "INTEGER\nAS\nBEGIN\n  RETURN @p_value;\nEND;");
      item("PROCEDURE", "PROCEDURE object_name @p_value INTEGER\nAS\nBEGIN\n  "
                        "SET NOCOUNT ON;\nEND;");
      item("TRIGGER", "TRIGGER object_name ON dbo.table_name AFTER "
                      "INSERT\nAS\nBEGIN\n  SET NOCOUNT ON;\nEND;");
    } else if (dialect == Dialect::Firebird) {
      item("FUNCTION", "FUNCTION object_name(p_value INTEGER) RETURNS INTEGER\nAS\nBEGIN\n  RETURN p_value;\nEND");
      item("PROCEDURE", "PROCEDURE object_name(p_value INTEGER)\nAS\nBEGIN\n  EXIT;\nEND");
    } else if (dialect == Dialect::SQLite)
      item("TRIGGER", "TRIGGER object_name AFTER INSERT ON table_name\nBEGIN\n "
                      " SELECT 1;\nEND;");
  }

public:
  Completer(Dialect d, std::string text, std::size_t at,
            const CatalogSnapshot *c, NameResolutionContext context,
            CompletionOptions o, bool allowEmbedded = true, bool recover = true)
      : dialect(d), source(std::move(text)), cursor(at), catalog(c),
        names(std::move(context)), options(std::move(o)),
        allowEmbeddedSql(allowEmbedded), recoverLiteral(recover) {
    names.dialect = d;
    if (d == Dialect::Oracle && options.language.extension == SqlExtension::None)
      oracleSessionOwner = names.schema;
    names.configureMySqlNamespaces(options.language.extension);
    if (options.language.extension == SqlExtension::SpannerPostgres && names.schema.empty()) names.schema = "public";
    options.maxItems =
        std::max<std::size_t>(1, std::min<std::size_t>(512, options.maxItems));
    options.maxCatalogEntries = std::max<std::size_t>(
        1, std::min<std::size_t>(8192, options.maxCatalogEntries));
  }
  CompletionResult run() {
    try {
      if (!scan())
        return result;
      stop();
      caseSensitiveRelations = mysql(dialect) && (!catalog || !catalog->relationNameEquals("A", "a"));
      // Rank by the spelling the binder would see. A quoted "Name" and
      // unquoted Name may refer to different columns in the same relation.
      if ((dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle) &&
          !detail::foldQueryNames(dialect, options.language.extension))
        bindingPrefix = canonicalName(prefix, quotedPrefix);
      followingDot = completionSymbolFollows('.');
      scopes();
      if (projectionStar && !projectionMarker()) {
        result.replacement = {cursor, cursor};
        return result;
      }
      // A blank T-SQL declaration starts a new binding. Do not fill it
      // with a variable already in scope, or overwrite an existing name.
      if (dialect == Dialect::SQLServer && !before.empty() && wordAt(before, before.size() - 1, "DECLARE") &&
          prefix.empty() && !quotedPrefix && result.replacement.begin == result.replacement.end) {
        const auto next = nextCompletionToken();
        result.metadataFresh = catalog && catalog->current();
        if (options.snippets && !options.columnListOnly && (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";"))) {
          const bool lower = options.keywordCase == KeywordCase::Lower;
          add("@name INT", lower ? "@name int" : "@name INT",
              "declare a scalar variable", CompletionKind::Snippet, 150, 1, 4);
          if (options.maxItems > 1)
            add("@rows TABLE", lower ? "@rows table (id int)" : "@rows TABLE (id INT)",
                "declare a table variable", CompletionKind::Snippet, 145, 1, 4);
        }
        result.suppressed = result.items.empty();
        return result;
      }
      bool historicalAlias = false;
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachHistoricalRead) &&
          !quotedPrefix && !followingDot && cursor == result.replacement.end && !before.empty() &&
          wordAt(before, before.size() - 1, "AS") && (fold(prefix) == "O" || fold(prefix) == "OF")) {
        const auto next = nextCompletionToken();
        if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") || isSymbol(*next, ")"))
          historicalAlias = selectContinuationGrammar(true);
      }
      if ((!historicalAlias && nameSite.kind == NameCompletionKind::AliasDeclaration) || routineSite.sqlServerDeclarationName) {
        result.suppressed = true;
        return result;
      }
      // A declaration can also be a partial clause (e.g. FROM t wh).
      // Allow keyword continuations after two letters, but never replace a
      // one-letter alias or the remaining text of a name being edited.
      const bool typingAlias = !historicalAlias && options.automatic && nameSite.implicitAlias && !prefix.empty();
      if (typingAlias && (prefix.size() == 1 || quotedPrefix || result.replacement.end > cursor)) {
        result.items.clear();
        result.suppressed = true;
        return result;
      }
      const bool memberSite = bool(dorisStructCompletion) || bool(clickHouseTupleCompletion);
      if (memberSite) {
        punctuationCompletion = true;
        expect = Expect::FixedKeywords;
      } else if (!historicalAlias) grammar();
      const bool windowList=windowOpening && openColumnList()==windowOpening &&
          (*windowOpening+1==before.size() || isSymbol(before.back(),","));
      if (options.columnListOnly && !rowSourceArgument && !distinctOnOpening() && !sqlServerSerializationList &&
          expect != Expect::JoinColumn && expect != Expect::JoinedUpdateColumn &&
          expect != Expect::WriteColumn && expect != Expect::ReferenceColumn && expect != Expect::ColumnList &&
          !windowList && !punctuationCompletion && pivotSite!=PivotSite::Aggregate &&
          !(expect == Expect::Expression && (expressionSlot || nameSite.expression)) &&
          !(expect == Expect::Relation && nameSite.kind != NameCompletionKind::None))
        return result;
      result.metadataFresh = catalog && catalog->current();
      const bool exasolLocal = dialect == Dialect::Exasol && qualifier.size() == 1 && before.size() >= 2 &&
          wordAt(before, before.size() - 2, "LOCAL") && isSymbol(before.back(), ".");
      const auto callOwner = callQualifier();
      const bool ownerSite = !callOwner && relationQualifierSite();
      const bool aliasSite = !memberSite && !callOwner && !ownerSite && completeExpressionQualifier();
      // No expression lookup here: the probe itself is a declared name,
      // so catalog/fuzzy matches can include the text just typed.
      const bool aliasKeywordsOnly = typingAlias && expect == Expect::Expression;
      if (dorisStructCompletion) {
        dorisStructChoices();
      } else if (clickHouseTupleCompletion) {
        clickHouseTupleChoices();
      } else if (aliasKeywordsOnly) {
        keywords();
        result.suppressed = result.items.empty();
      } else if (callOwner) callQualifiers(*callOwner);
      else if (aliasSite) variables();
      else if (ownerSite) relationQualifiers();
      else if (exasolLocal) exasolLocalAliases();
      else if (expect == Expect::CursorUpdateColumn || expect == Expect::JoinedUpdateColumn) columns();
      else if (expect == Expect::JoinColumn) joinColumns();
      else if (expect == Expect::WriteColumn || expect == Expect::ReferenceColumn) targetColumns();
      else if (expect == Expect::ColumnList) {
        ColumnBudget budget(*this);
        for (const auto &column:listColumns) {
          if (!budget.visit()) break;
          if (assignedColumns.count(key(column)) || !budget.accept(column)) continue;
          const auto comment = listColumnComments.find(column);
          add(column, spelling(column, quotedPrefix), columnListDetail, CompletionKind::Column, 145,
              std::string::npos, 0, result.replacement,
              {}, comment == listColumnComments.end() ? std::string_view{} : std::string_view(comment->second));
        }
        using Slot = NameCompletionProbe::ArrayKeySlot;
        if (options.snippets && nameSite.mysqlArraySlot != Slot::None && qualifier.empty() &&
            !quotedPrefix && !parameterPrefix) {
          const auto next = nextCompletionToken();
          if (next == tokens.end() || next->kind == TokenKind::End ||
              (next->kind == TokenKind::Symbol && (next->value == ")" || next->value == "," || next->value == ";"))) {
            const bool lower = options.keywordCase == KeywordCase::Lower ||
                (options.keywordCase == KeywordCase::Preserve && !prefix.empty() && prefix != fold(prefix));
            const bool wrap = nameSite.mysqlArraySlot == Slot::Key;
            std::string body = lower ? "cast(doc as unsigned array)" : "CAST(doc AS UNSIGNED ARRAY)";
            if (wrap) body = "(" + body + ")";
            add("CAST AS UNSIGNED ARRAY", body, "多值索引 · 替换选中的 JSON 表达式",
                CompletionKind::Snippet, 138, wrap ? 6 : 5, 3);
          }
        }
        if (indexExpressionList && !nameSite.tiDbPartialIndexColumn) functions();
      }
      else if (expect == Expect::OutputColumn) outputAliases();
      else if (expect == Expect::CatalogObject) {
        if (nameSite.duckDbDropTableMacro) objects(objectKind, true);
        else objects(objectKind);
      }
      else if (expect == Expect::RoutineObject) {
        objects(CatalogObjectKind::Function);
        objects(CatalogObjectKind::Procedure);
      }
      else if(expect==Expect::Type && !(castTypeSlot && dialect==Dialect::MySQL))objects(CatalogObjectKind::Type);
      else if (expect == Expect::Relation)
        relations();
      else if (expect == Expect::Procedure) {
        functions(Invocation::Procedure);
        if (options.language.extension == SqlExtension::Dameng) functions(Invocation::ExecuteScalar);
      }
      else if (expect == Expect::TriggerFunction)
        functions(Invocation::TriggerFunction);
      else if (expect == Expect::ExecuteModule) {
        if (!followingDot) catalogPrefixes();
        functions(Invocation::Procedure);
        functions(Invocation::ExecuteScalar);
      }
      else if (expect == Expect::CursorName)
        cursorNames(dialect == Dialect::Oracle);
      else if (expect == Expect::VariableTarget || expect == Expect::ScalarVariable) {
        variables();
        if (expect == Expect::ScalarVariable) oracleSequenceValues();
      }
      else if (expect == Expect::Statement) {
        if (routineSite.oracleProcedureName ||
            (options.language.extension == SqlExtension::Dameng && !prefix.empty() && !parameterPrefix && !routineHeader)) {
          functions(Invocation::Procedure);
          if (options.language.extension == SqlExtension::Dameng) functions(Invocation::ExecuteScalar);
        }
        if (routineHeader && (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle ||
                              (mysql(dialect) && !prefix.empty() && qualifier.empty())))
          variables();
      } else if (expect != Expect::Type && expect != Expect::CreateObject && expect != Expect::QueryStart && expect != Expect::ObjectDeclaration && expect != Expect::InspectionKeyword && expect != Expect::FixedKeywords &&
                 expect != Expect::SelectContinuation) {
        if (!oracleCollectionIndexSite) {
          outputAliases();
          columns();
        }
        variables();
        if (!nameSite.oracleReturningColumn) {
          functions();
          sqlServerFunctionPrefixes();
          if (expect == Expect::Expression) oracleSequenceValues();
        }
      }
      const bool showRelation = expect == Expect::Relation && mysql(dialect) &&
                                wordAt(before, 0, "SHOW") && wordAt(before, 1, "CREATE");
      if (!memberSite && !aliasKeywordsOnly && !exasolLocal && !callOwner && !ownerSite && !aliasSite && !showRelation) {
        keywords();
        snippets();
      }
      std::stable_sort(result.items.begin(), result.items.end(), betterCandidate);
      if (result.items.size() > options.maxItems) {
        result.truncated = true;
        result.items.resize(options.maxItems);
      }
    } catch (const CompilationAborted &) {
      result.items.clear();
      result.diagnostics.push_back(
          {DiagnosticCode::Stopped,
           {},
           "completion cancelled or resource budget exhausted"});
    } catch (const std::exception &e) {
      result.items.clear();
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidQueryShape, {}, e.what()});
    }
    return result;
  }
};
} // namespace
CompletionResult completeSql(Dialect d, std::string source, std::size_t cursor,
                             const CatalogSnapshot *catalog,
                             NameResolutionContext names,
                             CompletionOptions options) {
  return Completer(d, std::move(source), cursor, catalog, std::move(names),
                   std::move(options))
      .run();
}
const char *completionKindName(CompletionKind k) {
  switch (k) {
  case CompletionKind::Keyword:
    return "keyword";
  case CompletionKind::Snippet:
    return "snippet";
  case CompletionKind::Schema:
    return "schema";
  case CompletionKind::Table:
    return "table";
  case CompletionKind::View:
    return "view";
  case CompletionKind::Column:
    return "column";
  case CompletionKind::Alias:
    return "alias";
  case CompletionKind::Function:
    return "function";
  case CompletionKind::Procedure:
    return "procedure";
  case CompletionKind::Cursor:
    return "cursor";
  case CompletionKind::Label:
    return "label";
  case CompletionKind::Statistic:
    return "statistic";
  case CompletionKind::PreparedStatement:
    return "prepared-statement";
  case CompletionKind::Variable:
    return "variable";
  case CompletionKind::RoutineParameter:
    return "parameter";
  case CompletionKind::Type:
    return "type";
  case CompletionKind::Database:return "database";
  case CompletionKind::MaterializedView:return "materializedView";
  case CompletionKind::Index:return "index";
  case CompletionKind::Sequence:return "sequence";
  case CompletionKind::Trigger:return "trigger";
  case CompletionKind::Synonym:return "synonym";
  case CompletionKind::Package:return "package";
  case CompletionKind::Event:return "event";
  case CompletionKind::TableGroup:return "tableGroup";
  }
  return "unknown";
}
} // namespace quesail::sql::compiler
