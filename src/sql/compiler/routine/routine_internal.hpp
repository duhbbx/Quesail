#pragma once

#include "bounded_output.hpp"
#include "../../mysql_script.hpp"
#include "conversion_internal.hpp"
#include "firebird_context.hpp"
#include "local_scope.hpp"
#include "oracle_collection.hpp"
#include "oracle_qualified_iterator.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "mysql_generated.hpp"
#include "parser.hpp"
#include "sql_literal.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_control_flow.hpp"
#include "sqlserver_session.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>


namespace quesail::sql::compiler::routine_detail {

struct Failure {};
bool oracleIterationNumeric(ValueType type);
bool containsOracleIteratorClause(std::string_view sql);
bool mySqlTriggerExtensionSupported(SqlExtension extension);
bool supportsOracleCompatPackage(DialectProfile profile, bool postgresPackages);
std::optional<Diagnostic> unavailableRoutine(Dialect dialect, const LanguageOptions &options,
                                             std::size_t sourceBytes);
void recordDiagnostic(RoutineCompilation &out, std::size_t limit, Diagnostic diagnostic);
std::optional<std::string> firebirdLiteralBindingError(
    const ModelExpression &expression, const FirebirdDynamicSql &command,
    const LanguageOptions &options);
bool mysql(Dialect d);
bool mysqlEventDialect(Dialect dialect);
bool supportedEventUnit(IntervalUnit unit);
std::string structuralSpelling(const Token &token);

void lower(RoutineCompilation &out, const std::string &source,
           LanguageOptions opts, const CatalogSnapshot *catalog,
           NameResolutionContext names, std::optional<std::size_t> completionAt = {},
           NameCompletionProbe *probe = nullptr, const RoutineCompletionSite *completion = nullptr,
           std::vector<std::shared_ptr<const SqlServerBatchAnalysis>> *sqlServerLeafResults = nullptr);
void checkCursorRuntime(RoutineCompilation &out, const LanguageOptions &options);
void checkPreparedRuntime(RoutineCompilation &out, const LanguageOptions &options);
void observeRoutineLocalTableDdl(ScriptContext &script, const Compilation &compilation);
void observeRoutineNodeDdl(ScriptContext &script, Dialect dialect, const std::string &source,
                           SourceRange expression, const LanguageOptions &opts,
                           const NameResolutionContext &names);
void collectCstIdentifierRanges(const cst::GreenNode &node, std::size_t offset,
                                bool inIdent, bool inAlias, std::vector<SourceRange> &out);

class RoutineParser {
  Compilation lexed;
  std::vector<Token> tokens;
  std::unique_ptr<Parser> typeParser;
  cst::ParserCstEventRecorder *cstRecorder_ = nullptr;
  struct CstSpanGuard {
    const RoutineParser &parser;
    std::size_t handle = std::size_t(-1);
    std::size_t beginByte = 0;
    int initialUncaught = 0;
    CstSpanGuard(const RoutineParser &p, cst::SyntaxKind kind, std::size_t begin)
        : parser(p), beginByte(begin), initialUncaught(std::uncaught_exceptions()) {
      if (parser.cstRecorder_) handle = parser.cstRecorder_->openSpan(kind, begin);
    }
    ~CstSpanGuard() {
      if (!parser.cstRecorder_ || handle == std::size_t(-1)) return;
      if (std::uncaught_exceptions() == initialUncaught) {
        const std::size_t endByte = (parser.at > 0 && parser.at <= parser.tokens.size())
                                        ? parser.tokens[parser.at - 1].range.end
                                        : beginByte;
        parser.cstRecorder_->finishSpan(handle, endByte);
      } else {
        parser.cstRecorder_->abandonSpan(handle);
      }
    }
  };
  std::size_t at = 0, depth = 0;
  std::size_t handlerDepth = 0;

  // Keep declaration order in the AST and a name index for parser lookups.
  std::vector<std::map<std::string, ProceduralSymbolId>> symbolsByScope{1}
;
  std::map<std::pair<ProceduralScopeId, std::string>, ExceptionCondition> mysqlConditions;
  std::map<std::pair<ProceduralScopeId, std::string>, ProceduralCursorId> cursors;
  enum class OracleTypeKind { RefCursor, Record, Collection };
  struct OracleTypeReference {
    OracleTypeKind kind;
    std::uint32_t id;
  };
  std::map<std::pair<ProceduralScopeId, std::string>, OracleTypeReference> oracleTypes;
  std::map<std::vector<std::string>, OracleTypeReference> edbPackageTypes;
  std::set<std::vector<std::string>> loadedEdbTypePackages;
  std::set<std::string> seenPrepared;
  RoutineCompilation out;
  bool completionRecovery = false;
  RoutineCompletionSite *completionSite = nullptr;
  const CatalogSnapshot *catalog = nullptr;
  const NameResolutionContext *resolution = nullptr;
  ProceduralScopeId scope = 0;
  struct JumpTarget {
    std::uint32_t id; // Zero for a BEGIN ... END block.
    ProceduralScopeId scope;
    std::string label;
  };
  std::vector<JumpTarget> jumpTargets;
  std::uint32_t lastLoop = 0;
  std::optional<bool> oracleMemberFunction;

  bool functionContext() const { return oracleMemberFunction.value_or(out.model.function); }

  bool firebird() const { return lexed.dialect == Dialect::Firebird; }

  bool mariaOracle() const { return lexed.options.extension == SqlExtension::MariaDbOracle; }

  bool gaussProcedureProfile() const {
    return !out.model.function && lexed.options.supportsGaussProcedures(lexed.dialect);
  }
  bool edbProfile() const { return lexed.options.extension == SqlExtension::EdbAdvancedServer; }
  bool securityModeWritten = false;
  bool postgresVolatilityWritten = false;
  bool postgresLanguageWritten = false, postgresBodyWritten = false;
  unsigned pgCorpusAttrMask = 0;

  bool dameng() const { return lexed.options.extension == SqlExtension::Dameng; }
  DialectRoutineTraits routineTraits() const { return dialectRoutineTraits(DialectProfile{lexed.dialect, lexed.options.extension}); }

  const Token &token(std::size_t n = 0) const {
    return tokens.at(std::min(at + n, tokens.size() - 1));
  }

  bool is(std::string_view s, std::size_t n = 0) const {
    return structuralSpelling(token(n)) == s;
  }

  Token take() {
    checkStop(lexed);
    auto t = token();
    if (t.kind != TokenKind::End)
      ++at;
    return t;
  }

  bool eat(const std::string &s) {
    if (!is(s))
      return false;
    take();
    return true;
  }

  [[noreturn]] void fail(const std::string &text,
                         DiagnosticCode code = DiagnosticCode::ExpectedToken) {
    failAt(token().range, text, code);
  }

  [[noreturn]] void failAt(SourceRange range, const std::string &text, DiagnosticCode code) {
    recordDiagnostic(out, lexed.options.limits.diagnostics, {code, range, text});
    throw Failure{};
  }

  void need(const std::string &s) {
    if (!eat(s))
      fail("expected '" + s + "' in routine");
  }

  static const std::set<std::string> &sqlServerScalarStops() {
    static const std::set<std::string> keywords = {
        ";", "DECLARE", "SET", "SELECT", "INSERT", "UPDATE", "DELETE", "MERGE", "RETURN", "IF",
        "WHILE", "BEGIN", "END", "ELSE", "EXEC", "EXECUTE", "THROW", "PRINT", "BREAK", "CONTINUE", "OPEN",
        "FETCH", "CLOSE", "DEALLOCATE", "COMMIT", "ROLLBACK", "WITH"};
    return keywords;
  }

  // Embedded DML may contain SELECT, SET, UPDATE, etc. Those boundaries
  // belong to the SQL parser. Hand the following procedural statement back
  // to the routine parser, outside calls, quoted text and CASE expressions.
  static const std::set<std::string> &sqlServerSqlStops() {
    static const std::set<std::string> keywords = {
        ";", "END", "ELSE", "PRINT", "RETURN", "IF", "WHILE", "BREAK", "CONTINUE"};
    return keywords;
  }

  static const std::set<std::string> &sqlServerDeclarationStops() {
    static const auto stops = [] {
      auto result = sqlServerScalarStops();
      result.insert(",");
      return result;
    }();
    return stops;
  }

  void statementEnd(bool scalar = false) {
    if (completionRecovery && (lexed.dialect == Dialect::Oracle || out.model.mySqlTrigger) && token().kind == TokenKind::End)
      return;
    if (lexed.dialect == Dialect::SQLServer &&
        (is("END") || is("ELSE") || token().kind == TokenKind::End ||
         (!is(";") && !is("THROW") && (scalar ? sqlServerScalarStops() : sqlServerSqlStops())
              .count(structuralSpelling(token())))))
      return;
    need(";");
  }

  SourceRange statementExpression(bool scalar = false) {
    if (lexed.dialect == Dialect::SQLServer)
      return expressionUntil(scalar ? sqlServerScalarStops() : sqlServerSqlStops());
    return expressionUntil({";"});
  }

  SourceRange sqlServerControlPredicate() {
    return expressionUntil(sqlServerScalarStops(), false, jumpTargets.empty()
        ? std::initializer_list<const char *>{}
        : std::initializer_list<const char *>{"BEGIN", "IF", "WHILE", "SELECT", "SET", "EXEC",
                                               "PRINT", "RETURN", "BREAK", "CONTINUE"});
  }
  std::string name(bool variable = true);

  std::vector<std::string> qualified() {
    std::vector<std::string> n{name(false)};
    while (eat(".")) {
      if (n.size() >= 3)
        fail("routine name has too many qualifiers");
      n.push_back(name(false));
    }
    return n;
  }

  std::uint32_t node(ProceduralAstNode n) {
    if (out.model.nodes.size() >= lexed.options.limits.nodes)
      fail("procedural node budget exceeded", DiagnosticCode::ResourceLimit);
    out.model.nodes.push_back(ProceduralModelNode{std::move(n), {}, false, {}});
    return std::uint32_t(out.model.nodes.size() - 1);
  }

  ProceduralScopeId enter() {
    if (++depth > lexed.options.limits.nesting)
      fail("procedural scope nesting exceeded", DiagnosticCode::ResourceLimit);
    auto id = ProceduralScopeId(out.model.scopes.size());
    out.model.scopes.push_back(
        {id, scope, {token().range.begin, token().range.begin}, {}, {}, {}, {}, {}, {}});
    if (out.model.edbSpl) out.model.scopes.back().edbAutonomous = out.model.scopes[scope].edbAutonomous;
    symbolsByScope.emplace_back();
    scope = id;
    return id;
  }

  void leave() {
    out.model.scopes[scope].origin.end = token().range.begin;
    scope = out.model.scopes[scope].parent;
    --depth;
  }

  ProceduralSymbolId findInScope(ProceduralScopeId owner, const std::string &name) const {
    const auto &names = symbolsByScope[owner];
    const auto found = names.find(name);
    return found == names.end() ? 0 : found->second;
  }

  ProceduralSymbolId find(const std::string &n) const {
    for (auto s = scope; s; s = out.model.scopes[s].parent)
      if (const auto id = findInScope(s, n)) return id;
    return 0;
  }
  ProceduralSymbolId declare(ProceduralSymbol v);
  ProceduralSymbolId declareImplicit(std::string name, std::string type, unsigned dimensions = 0,
                                     bool readOnly = false);

  void declareTriggerVariables() {
    declareImplicit("new", "record");
    declareImplicit("old", "record");
    for (auto variable : {"tg_when", "tg_level", "tg_op"}) declareImplicit(variable, "text");
    for (auto variable : {"tg_name", "tg_relname", "tg_table_name", "tg_table_schema"})
      declareImplicit(variable, "name");
    declareImplicit("tg_relid", "oid");
    declareImplicit("tg_nargs", "integer");
    declareImplicit("tg_argv", "text", 1);
  }
  SourceRange expressionUntil(const std::set<std::string> &stops, bool stopAtFirebirdCursor = false,
                              std::initializer_list<const char *> tailKeywords = {},
                              std::pair<std::string_view, std::string_view> stopPhrase = {});
  ProceduralSymbolId qualifiedLocal(const std::string &label, const std::string &spelling) const;
  void importEdbPackageTypes(const std::vector<std::string> &package, SourceRange use, bool ownPackage);
  std::optional<OracleTypeReference> findOracleType(const std::vector<std::string> &name) const;

  std::uint32_t oraclePlainType(const BasicTypeSpec<std::vector<std::string>> &type,
                                OracleTypeKind kind) const {
    if (type.anchor != TypeAnchor::None || !type.arguments.empty() || !type.modifiers.empty() ||
        type.arrayDimensions || type.intervalType || type.lengthSemantics) return 0;
    const auto local = findOracleType(type.name);
    return local && local->kind == kind ? local->id : 0;
  }

  OracleRefCursorTypeId cursorVariableType(const BasicTypeSpec<std::vector<std::string>> &syntax,
                                          ProceduralSymbolId source) const {
    if (lexed.dialect != Dialect::Oracle && !out.model.edbSpl) return 0;
    if (syntax.anchor == TypeAnchor::Type && source)
      return out.model.symbols[source].oracleRefCursorType;
    return oraclePlainType(syntax, OracleTypeKind::RefCursor);
  }
  BasicTypeSpec<std::vector<std::string>> mariaDbAnchor(ProceduralSymbolId &typeSource,
                                                        ProceduralCursorId *rowCursor, bool routineResult);
  BasicTypeSpec<std::vector<std::string>> mariaDbRow(std::shared_ptr<const MariaDbRowType> &output,
                                                   bool routineResult);
  BasicTypeSpec<std::vector<std::string>> type(ProceduralSymbolId &typeSource,
                                               TypeUse use = TypeUse::Declaration,
                                               ProceduralCursorId *rowCursor = nullptr,
                                               std::vector<std::string> *sourceFields = nullptr,
                                               bool routineResult = false,
                                               std::shared_ptr<const MariaDbRowType> *rowType = nullptr,
                                               bool consumeMysqlCharset = true);
  void consumeMySqlTypeAttributes(SourceRange &origin);


  bool recordType(const BasicTypeSpec<std::vector<std::string>> &type,
                  ProceduralSymbolId source) const {
    if (type.arrayDimensions) return false;
    if (type.anchor == TypeAnchor::RowType) return true;
    if (source) return out.model.symbols[source].record;
    return
        (lexed.dialect == Dialect::PostgreSQL && type.anchor == TypeAnchor::None &&
         !type.name.empty() && type.name.back() == "record" &&
         (type.name.size() == 1 || (type.name.size() == 2 && type.name.front() == "pg_catalog")));
  }
  void resolveOracleVariableType(ProceduralSymbol &symbol) const;
  void variableDeclaration(bool hasDeclare);
  void firebirdDeclarationType(ProceduralSymbol &symbol, TypeUse use);
  SourceRange firebirdInitializer(const std::set<std::string> &stops);
  void firebirdVariable();

  void oracleTypeKeywords(std::initializer_list<const char *> words) {
    if (completionSite && completionSite->offset == token().range.begin)
      completionSite->keywords.assign(words.begin(), words.end());
  }
  std::uint32_t oracleRecordDeclaration(ProceduralAstNode declaration, std::string name, SourceRange origin);
  std::uint32_t oracleCollectionDeclaration(ProceduralAstNode declaration, std::string name, SourceRange origin);
  std::uint32_t oracleTypeDeclaration();
  enum class MySqlConditionUse { Declaration, Handler, Signal };
  ExceptionCondition mysqlConditionValue(MySqlConditionUse use);
  std::uint32_t mysqlConditionDeclaration(bool header = false);
  using HandlerKey = std::tuple<ExceptionConditionKind, std::uint32_t, std::string>;

  HandlerKey mysqlHandlerKey(const ExceptionCondition &condition) {
    const auto key = [](const ExceptionCondition &c) {
      return HandlerKey{c.kind, c.errorCode, c.sqlState};
    };
    return key(condition.kind == ExceptionConditionKind::Named ? namedMySqlCondition(condition) : condition);
  }

  const ExceptionCondition &namedMySqlCondition(const ExceptionCondition &condition) {
    for (auto block = scope; block; block = out.model.scopes[block].parent) {
      const auto found = mysqlConditions.find({block, condition.name.front()});
      if (found != mysqlConditions.end()) return found->second;
    }
    failAt(condition.origin, "undeclared MySQL condition: " + condition.name.front(),
           DiagnosticCode::InvalidQueryShape);
  }
  ExceptionCondition mariaPlCondition(bool handler);
  void mysqlSignal(ProceduralAstNode &n);
  std::uint32_t mysqlHandlerDeclaration(std::set<HandlerKey> &registered);
  std::vector<std::uint32_t> pendingDeclarations;

  void requireUnusedLoopLabel(const std::string &label,std::size_t begin) {
    if (!label.empty() && std::any_of(jumpTargets.begin(),jumpTargets.end(),[&](const auto &target) {
          return target.label==label;
        }))
      failAt({begin,token().range.begin},"duplicate active label: "+label,DiagnosticCode::DuplicateAlias);
  }

  void beginLoop(ProceduralAstNode &node) {
    if (mysql(lexed.dialect) || firebird()) requireUnusedLoopLabel(node.loopLabel, node.origin.begin);
    node.loop=++lastLoop;
    jumpTargets.push_back({node.loop,node.scope,node.loopLabel});
  }
  void endLoop(const ProceduralAstNode &node, const std::string &keyword);

  bool mysqlBlockLabelAhead() const {
    return mysql(lexed.dialect) && (token().kind==TokenKind::Word || token().kind==TokenKind::Identifier) &&
        is(":",1) && is("BEGIN",2);
  }

  bool hasLabel() const {
    return lexed.dialect == Dialect::PostgreSQL ? is("<<") : is("<") && is("<", 1);
  }
  std::string readLabel();
  std::string loopLabel(bool my, bool pl);
  void loopJump(ProceduralAstNode &node, bool my);
  std::vector<std::uint32_t> list(const std::set<std::string> &ends,
                                  std::optional<RoutineEnd> closingKeyword = {});
  void firebirdExceptionHandlers(ProceduralAstNode &block, bool hasStatements);
  void firebirdRaise(ProceduralAstNode &n);
  void exceptionHandlers(ProceduralAstNode &block);
  std::uint32_t tryCatch();

  std::uint32_t oracleSubprogramBody(bool function, std::string_view name) {
    struct Restore {
      std::optional<bool> &active, previous;
      ~Restore() { active = previous; }
    } restore{oracleMemberFunction, std::exchange(oracleMemberFunction, std::optional<bool>{function})};
    return block(!is("BEGIN") && !is("<"), name);
  }
  std::uint32_t oracleLocalSubprogram();
  void oracleCheckForwardDeclarations(const ProceduralScope &enclosing);
  std::uint32_t block(bool oracleHeader = false, std::string_view oracleEndName = {});
  void caseStatement(ProceduralAstNode &n);

  ProceduralCursorId oracleVisibleCursor(const std::string &cursor, const std::string &label = {}) const {
    for (auto owner = scope; owner; owner = out.model.scopes[owner].parent) {
      if (!label.empty() && out.model.scopes[owner].label != label) continue;
      if (const auto found = cursors.find({owner, cursor}); found != cursors.end()) return found->second;
      if (!label.empty() || findInScope(owner, cursor)) break;
    }
    return 0;
  }
  std::vector<std::string> oracleCursorNameAt(std::size_t index) const;

  ProceduralCursorId oracleNamedCursorAhead(std::size_t index) const {
    const auto name = oracleCursorNameAt(index);
    if (name.empty()) return 0;
    return name.size() == 1 ? oracleVisibleCursor(name.front()) : oracleVisibleCursor(name.back(), name.front());
  }
  ProceduralSymbolId oracleIterationRefCursorAhead(std::size_t index) const;

  bool oracleDynamicIterationAhead() const {
    return is("(") && is("EXECUTE", 1) && is("IMMEDIATE", 2);
  }
  bool oracleLegacyForTail(std::size_t start);

  bool oracleStaticIterationQueryAhead() {
    std::size_t look = 0;
    while (is("(", look) && look < lexed.options.limits.nesting) ++look;
    if (look && completionSite && token(look).range.begin == completionSite->offset)
      completionSite->queryForStart = true;
    return look && (is("SELECT", look) || is("WITH", look));
  }
  bool queryForAhead();
  void queryFor(ProceduralAstNode &n);
  void oracleForall(ProceduralAstNode &n);
  void firebirdQueryFor(ProceduralAstNode &n);

  std::uint32_t postgresDiagnosticValue(const std::set<std::string> &stops) {
    ProceduralAstNode value;
    value.kind = ProceduralKind::PostgresDiagnosticValue;
    value.scope = scope;
    value.origin = value.expression = expressionUntil(stops);
    return node(std::move(value));
  }

  bool postgresDiagnosticWord(const std::string &word) const {
    return lexed.dialect == Dialect::PostgreSQL && is(word) &&
           !is(":=", 1) && !is("=", 1) && !is(".", 1) && !is("[", 1);
  }

  std::string sqlStateCode() {
    if (token().kind != TokenKind::String || token().value.size() != 5 ||
        token().value.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos)
      fail("SQLSTATE must be a five-character uppercase code");
    return take().value;
  }
  void postgresRaise(ProceduralAstNode &n);

  void postgresAssert(ProceduralAstNode &n) {
    n.kind = ProceduralKind::PostgresAssert;
    n.expression = expressionUntil({",", ";"});
    if (eat(",")) n.children.push_back(postgresDiagnosticValue({";"}));
    need(";");
  }
  void postgresArrayFor(ProceduralAstNode &n);
  void numericFor(ProceduralAstNode &n);
  ProceduralSymbolId scalarTarget(std::string_view action, ProceduralAstNode *assignment = nullptr,
                                  bool mySqlSet = false);

  Token mysqlDiagnosticValue(std::string_view owner) {
    if (atCompletionSite()) completionSite->scalarVariable=true;
    const auto kind=token().kind;
    if (kind!=TokenKind::String && kind!=TokenKind::Number && kind!=TokenKind::Variable &&
        kind!=TokenKind::Word && kind!=TokenKind::Identifier)
      fail(std::string(owner)+" requires a simple literal or variable");
    return take();
  }
  void getMySqlDiagnostics(ProceduralAstNode &n);
  void getDiagnostics(ProceduralAstNode &n);
  void tsqlThrow(ProceduralAstNode &n);
  std::pair<std::size_t, std::size_t> selectIntoTokens(std::size_t begin, std::size_t end);

  ProceduralCursorId findCursor(const std::string &spelling) const {
    for (auto visible = scope; visible; visible = out.model.scopes[visible].parent) {
      const auto found = cursors.find({visible, spelling});
      if (found != cursors.end()) return found->second;
    }
    return 0;
  }
  ProceduralCursorId declareCursor(ProceduralCursor cursor);
  std::uint32_t oracleCursorDeclaration();

  void mariaPlCursorCall(ProceduralAstNode &n, bool argumentsAllowed) {
    auto &use = n.cursor.emplace();
    use.origin = token().range;
    if (atCompletionSite()) completionSite->cursorName = true;
    const auto spelling = name();
    use.cursor = findCursor(spelling);
    if (!use.cursor)
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, use.origin, "undeclared MariaDB cursor: " + spelling});
    if (argumentsAllowed) cursorArguments(n);
  }
  void oracleCursorCall(ProceduralAstNode &n, bool argumentsAllowed = true);
  void cursorArguments(ProceduralAstNode &n);
  void oracleBulkFetchTargets(OracleBulkFetch &fetch);
  void oracleCursorStatement(ProceduralAstNode &n);

  bool postgresBoundCursorAhead() const {
    if (token().kind != TokenKind::Word && token().kind != TokenKind::Identifier) return false;
    return is("CURSOR", 1) || (is("SCROLL", 1) && is("CURSOR", 2)) ||
           (is("NO", 1) && is("SCROLL", 2) && is("CURSOR", 3));
  }

  PgCursorScroll postgresCursorScroll() {
    if (eat("SCROLL")) return PgCursorScroll::Yes;
    if (!eat("NO")) return PgCursorScroll::Default;
    need("SCROLL");
    return PgCursorScroll::No;
  }
  std::uint32_t postgresBoundCursorDeclaration();
  bool postgresCursorForAhead(std::size_t i);
  void postgresCursorVariable(ProceduralAstNode &node, bool boundRequired = false);
  void postgresCursorStatement(ProceduralAstNode &statement);
  std::uint32_t cursorDeclaration();
  std::uint32_t firebirdCursorDeclaration();
  void firebirdCursorStatement(ProceduralAstNode &statement);
  void cursorStatement(ProceduralAstNode &n);
  void selectTargets(ProceduralAstNode &n, std::size_t begin, std::size_t end);
  void firebirdReturningTargets(ProceduralAstNode &statement, std::size_t end);
  void firebirdProcedureTargets(ProceduralAstNode &statement, std::size_t end);
  void preparedCompletion(std::size_t first,std::size_t end);
  bool oracleProcedureInvocation(ProceduralAstNode &n);
  std::uint32_t mysqlSetAssignments(ProceduralAstNode n, bool eventBody);
  std::uint32_t statement(bool eventBody = false, ProceduralSymbolId bulkIndex = 0);
  bool oracleIndexedFieldWrite(ProceduralAstNode &n);
  bool oracleCollectionWrite(ProceduralAstNode &n);

  bool postgresArgumentMode(ProceduralSymbol &parameter) {
    if (eat("VARIADIC")) parameter.postgresVariadic = true;
    else if (eat("INOUT")) parameter.mode = ParameterMode::InOut;
    else if (eat("OUT")) parameter.mode = ParameterMode::Out;
    else if (eat("IN")) parameter.mode = eat("OUT") ? ParameterMode::InOut : ParameterMode::In;
    else return false;
    return true;
  }
  void postgresParameter(ProceduralSymbol &parameter);
  void postgresResult();
  ParameterMode damengParameterMode(bool inputOnly = false);
  void parameters(std::vector<ProceduralSymbolId> &parameters, bool oracleLocal = false);

  bool atCompletionSite() const {
    return completionSite && token().range.begin == completionSite->offset;
  }

  void completionKeywords(std::initializer_list<const char *> words) {
    if (atCompletionSite()) completionSite->keywords.assign(words.begin(), words.end());
  }
  enum class PostgresParsedLanguage { Sql, PlPgSql, External };
  PostgresParsedLanguage postgresRoutineLanguage(std::string *externalName = nullptr,
                                                 SourceRange *externalOrigin = nullptr);

  ProceduralWriteTarget dynamicDestination(std::string_view action) {
    const auto begin = token().range.begin;
    ProceduralAstNode target;
    const auto symbol = scalarTarget(action, &target);
    const SourceRange origin{begin, tokens[at - 1].range.end};
    if (completionSite && completionSite->offset >= origin.begin && completionSite->offset < origin.end)
      completionSite->variableTarget = true;
    return {symbol, std::move(target.targetField), origin, target.targetFieldOrigin,
            std::move(target.targetFieldPath)};
  }
  void dynamicDestinationList(std::vector<ProceduralWriteTarget> &targets, std::string_view action,
                              bool oracleBulk = false);

  SourceRange dynamicCommandExpression(const std::set<std::string> &ends,
                                       std::initializer_list<const char *> tailKeywords = {}) {
    const auto first = at;
    const auto expression = expressionUntil(ends, false, tailKeywords);
    if (first == at) fail("EXECUTE requires a command expression");
    if (completionSite && at == first + 1 && tokens[first].kind == TokenKind::String &&
        completionSite->offset == tokens[first].range.begin)
      completionSite->dynamicSqlLiteral = true;
    return expression;
  }
  void firebirdDynamicCommand(ProceduralAstNode &n, bool loop);
  void oracleDynamicCommand(ProceduralAstNode &n, bool openCursor = false, bool bulk = false);
  void postgresDynamicCommand(ProceduralAstNode &n, bool intoAllowed, const char *terminator = ";");
  std::uint32_t sqlRoutineStatement(bool atomic);
  std::uint32_t sqlRoutineBlock(bool atomic);

  void prepareEdbSplRoutine() {
    if (!out.model.edbSpl) return;
    if (!securityModeWritten) out.model.securityDefiner = true;
    for (const auto id : out.model.parameters) {
      auto &parameter = out.model.symbols.at(id);
      if (parameter.mode == ParameterMode::In) parameter.constant = true;
    }
  }
  void postgresRoutine();
  void postgresDirectives();
  void postgresQuotedBody(const Token &body);
  void postgresDo();
  OracleSqlMacro oracleSqlMacro(const Token &attribute);
  void sqlServerInlineBody();
  void attributes(bool offerDamengEncryption = false);
  void edbPackageOptions(EdbPackageOptions &options);
  void oraclePackageBody();


  std::uint32_t eventTime(const std::set<std::string> &ends) {
    ProceduralAstNode value;
    value.kind = ProceduralKind::EventScheduleExpression;
    value.scope = scope;
    value.origin = value.expression = expressionUntil(ends);
    return node(std::move(value));
  }
  MySqlEventSchedule eventSchedule();


  void routineIfNotExists() {
    const auto start = take().range.begin;
    completionKeywords({"NOT EXISTS"});
    need("NOT");
    completionKeywords({"EXISTS"});
    const auto end = token().range.end;
    need("EXISTS");
    out.model.ifNotExists = true;
    out.model.ifNotExistsOrigin = SourceRange{start, end};
  }
  void mysqlEventDefinition(bool currentRole);
  void firebirdParameters(std::vector<ProceduralSymbolId> &parameters, bool output);
  void firebirdTriggerHeader(FirebirdTrigger &trigger);

  void damengEncryption() {
    completionKeywords({"WITH ENCRYPTION"});
    if (!is("WITH")) return;
    const auto start = take().range.begin;
    completionKeywords({"ENCRYPTION"});
    need("ENCRYPTION");
    out.model.damengEncryption = SourceRange{start, tokens[at - 1].range.end};
  }
  void mySqlTriggerDefinition(bool currentRole);
  void damengTriggerDefinition();
  bool sqlServerModuleOptions();
  void sqlServerTriggerDefinition();
  void firebirdRoutine();


public:
  RoutineParser(Dialect d, std::string text, LanguageOptions opts, bool recovery = false,
                RoutineCompletionSite *site = nullptr, const CatalogSnapshot *catalog = nullptr,
                const NameResolutionContext *resolution = nullptr);
  void setCstEventRecorder(cst::ParserCstEventRecorder *recorder) { cstRecorder_ = recorder; }
  RoutineCompilation parse(bool sqlServerBatch = false);
};

void syncRoutineModelMetadata(RoutineModel &model);
struct RoutineModelSyncGuard {
  RoutineModel &model;
  ~RoutineModelSyncGuard() { syncRoutineModelMetadata(model); }
};

} // namespace quesail::sql::compiler::routine_detail
