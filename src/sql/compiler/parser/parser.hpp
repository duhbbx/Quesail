#pragma once
#include "parser_types.hpp"
#include "parser_hooks.hpp"
#include "quesail/sql/compiler/parser_symbol_index.hpp"
#include "quesail/sql/compiler/speculative_fork.hpp"
namespace quesail::sql::compiler {
class Parser {
  friend struct OracleCorpusExtensions; friend struct SqlServerCorpusExtensions; friend struct MySqlCorpusExtensions;
public:
  explicit Parser(Compilation &context);
  virtual ~Parser() = default;
  void parse();
  void setNameCompletionProbe(NameCompletionProbe *probe) { nameCompletionProbe_ = probe; }
  void setCstEventRecorder(cst::ParserCstEventRecorder *recorder) { cstRecorder_ = recorder; }
  const std::vector<Diagnostic> &analysisDiagnostics() const { return analysisDiagnostics_; }
  BasicTypeSpec<std::vector<std::string>> parseTypeAt(std::size_t byteOffset);
  std::pair<ModelTrigger, std::size_t> parseMySqlTriggerHeaderAt(std::size_t byteOffset); std::string canon(const NamePart &p) const { return canonicalIdentifier(context_.dialect, p.text, p.quoted); } std::vector<std::string> canon(const QualifiedName &q) const { return canonicalNames(context_.dialect, q); }
  std::vector<SqlServerDynamicParameter> sqlServerDynamicParameterDeclarations();
  const ParsedProgram &parsed() const { return parsed_; } ParsedProgram takeParsed() { return std::move(parsed_); }
  const ModelExpression &astExpr(ExprId id) const { return parsed_.expression(id); } ModelExpression &astExprMut(ExprId id) { return parsed_.mutableExpression(id); } ExprId astAddExpr(ModelExpression node) { return parsed_.addExpr(std::move(node)); }
  const ModelStatement &astQuery(QueryId id) const { return parsed_.query(id); } ModelStatement &astQueryMut(QueryId id) { return parsed_.mutableQuery(id); } QueryId astAddQuery(ModelStatement query) { return parsed_.addQuery(std::move(query)); }
  std::size_t astExprCount() const { return parsed_.exprCount(); } std::size_t astQueryCount() const { return parsed_.queryCount(); }
  // Procedural dollar-quoted bodies supply a separately lexed stream whose
  // ranges still refer to this compilation source. Only used for type parsing.
  void setTypeTokenStream(const std::vector<Token> &);
protected:
  Compilation &context_; ParsedProgram parsed_;
  DialectCapabilities caps_;
  ParserHooks hooks_;
  std::vector<Token> tokens_;
  ParserTokenIndex tokenIndex_;
  std::size_t cursor_ = 0, depth_ = 0, syntaxNodes_ = 0, caseDepth_ = 0; friend class ParserCheckpoint; ParserCheckpoint makeCheckpoint() noexcept; void advanceCursorTo(std::size_t nextCursor) noexcept;
  void checkCaseDepth() const;
  std::vector<std::size_t> mysqlClosingParens_;
  mutable LookaheadMemoCache lookaheadMemo_;
  mutable SpeculativeForkEngine speculativeFork_;
  SpeculativeForkDecision probeSpeculative(SpeculativeForkKind kind, std::size_t ahead = 0) const {
    return speculativeFork_.probe(context_.dialect, tokens_, cursor_ + ahead, kind);
  }
  bool mergeOutput_ = false;
  bool postgresReturning_ = false;
  bool oracleReturning_ = false;
  bool postgresTriggerPredicate_ = false;
  bool gbaseFragmentPredicate_ = false;
  bool oraclePaginationExpression_ = false;
  bool mysqlIndexDefiningTable_ = false;
  struct MySqlIndexCastSite {
    std::size_t begin;
    IndexElement &key;
    bool alreadyMultiValued;
  };
  MySqlIndexCastSite *mysqlIndexCast_ = nullptr;
  void mysqlArraySuffix(std::size_t begin, const BasicTypeSpec<std::vector<std::string>> &type,
                        std::string_view charset = {}, bool explicitInteger = false);
  const ModelDdl *mysqlExpressionIndex_ = nullptr;
  const ModelDdl *tiDbPartialIndex_ = nullptr;
  OracleFlashbackCompletion oracleFlashbackExpression_ = OracleFlashbackCompletion::None;
  std::vector<Diagnostic> analysisDiagnostics_;
  bool recoveryEnabled_ = false;
  bool statementRecovered_ = false;
  cst::ParserCstEventRecorder *cstRecorder_ = nullptr;
  struct CstSpanGuard {
    const Parser &parser;
    std::size_t handle = std::size_t(-1), beginByte = 0;
    CstSpanGuard(const Parser &p, cst::SyntaxKind kind, std::size_t begin)
        : parser(p), beginByte(begin) {
      if (parser.cstRecorder_) handle = parser.cstRecorder_->openSpan(kind, beginByte);
    }
    ~CstSpanGuard() {
      if (!parser.cstRecorder_ || handle == std::size_t(-1)) return;
      if (parser.cursor_ > 0 && parser.previous().range.end > beginByte)
        parser.cstRecorder_->finishSpan(handle, parser.previous().range.end);
      else
        parser.cstRecorder_->abandonSpan(handle);
    }
  };
  bool recoveryBudgetRemaining() const;
  ExprId makeErrorExpr(SourceRange range);
  void reportDiagnostic(DiagnosticCode code, SourceRange range, std::string message,
                        std::string expected = {}) const;
  bool expectRecoverable(std::string_view spelling);
  bool atJoinBoundary() const;
  bool atSelectClauseBoundary() const;
  void syncToClauseBoundary(bool stopAtComma, bool stopAtCloseParen);
  void syncToJoinOrClauseBoundary(bool stopAtComma);
  void syncInsideParens(bool stopAtComma);
  void syncDmlAssignmentBoundary();
  std::optional<ExprId> recoverMissingExpression(std::size_t begin, bool stopAtComma, bool stopAtCloseParen);
  ExprId parseRecoverableBinaryRhs(std::size_t begin, int operandMinimum, bool postgresqlRestricted);
  ExprId parseRecoverableCaseBranchExpr(std::size_t begin);
  bool recordingExpected_ = false;
  std::size_t expectedTokenIndex_ = 0;
  mutable std::unordered_set<std::string> seenExpectedKeywords_;
  mutable std::unordered_set<std::string> seenExpectedSymbols_;
  void recordExpectedSpelling(std::string_view spelling) const;
  void recordExpectedIdentifier() const;
  void recordExpectedExpression() const;
  void recordExpectedTypeName() const;
  std::size_t projectionExpressionDepth_ = 0;
  std::size_t postgresSubstringInputDepth_ = 0;
  bool clickHouseLambdaAhead() const;
  ExprId lambdaExpression();
  const Token &current() const;
  void seek(std::size_t byteOffset);
  ModelTrigger mySqlTriggerHeader(bool drop);
  std::uint64_t mySqlStorageParameter(bool size);
  std::optional<ModelStatement> spannerChangeStreamStatement();
  bool spannerChangeReadAhead() const;
  ModelTable spannerChangeReadSource();
  const Token &previous() const;
  bool at(std::string_view spelling, std::size_t ahead = 0) const;
  std::size_t keywordPhraseLength(std::string_view words) const;
  std::optional<std::size_t> privilegeOnOffset(std::string_view recipient, bool allowOnCommit = false) const;
  bool eat(std::string_view spelling);
  Token take();
  void expect(std::string_view spelling);
  [[noreturn]] void fail(std::string message,
                         DiagnosticCode code = DiagnosticCode::ExpectedToken,
                         std::string expected = {}) const;
  [[noreturn]] void failAt(DiagnosticCode code, SourceRange range, std::string message,
                           std::string expected = {}) const;
  bool unreservedNameAhead(std::size_t ahead) const;
  virtual bool nameToken() const;
  bool functionNameToken() const { return hooks_.expr.functionNameToken ? hooks_.expr.functionNameToken(*this) : nameToken(); }
  bool defaultFunctionNameToken() const { return nameToken(); }
  bool typeNameToken() const {
    if (recordingExpected_ && cursor_ == expectedTokenIndex_) recordExpectedTypeName();
    return hooks_.expr.typeNameToken ? hooks_.expr.typeNameToken(*this) : nameToken();
  }
  bool defaultTypeNameToken() const { return nameToken(); }
  bool contextualIdentifier(std::string_view word) const { return hooks_.expr.contextualIdentifier ? hooks_.expr.contextualIdentifier(*this, word) : false; }
  bool bareProjectionAliasToken() const { return hooks_.expr.bareProjectionAliasToken ? hooks_.expr.bareProjectionAliasToken(*this) : nameToken(); }
  bool trailingProjectionAlias() const;
  NamePart namePart(bool qualified = false);
  NamePart declaredAlias();
  QualifiedName qualifiedName(bool allowStar = false,
                              NameCompletionKind kind = NameCompletionKind::None,
                              bool columnExpression = false);
  QualifiedName referencedName(NameCompletionKind kind) { return qualifiedName(false, kind); }
  struct CompletionCteScope {
    std::vector<std::string> &names;
    const std::size_t size;
    const bool shared;
    explicit CompletionCteScope(std::vector<std::string> &names, bool shared = false)
        : names(names), size(names.size()), shared(shared) {}
    ~CompletionCteScope() { if (!shared) names.resize(size); }
  };
  std::vector<std::string> completionCtes_;
  bool completionNameAhead() const;
  bool mysqlColumnReplacementGuard();
  void mysqlColumnPlacement(const QualifiedName &, BasicAlterAction<std::string, std::vector<std::string>> &);
  void mysqlIndexDirectives(ModelDdl &);
  bool mysqlAlterDirective(ModelDdl &);
  void noteReferencedName(NameCompletionKind);
  void noteTableColumn(const QualifiedName &table, const std::optional<NamePart> &alias = {});
  void noteTableColumn(const ModelTable &); void noteTableColumn(const std::vector<std::string> &name) { ModelTable t; t.name = name; noteTableColumn(t); }
  NameCompletionProbe *nameCompletionProbe_ = nullptr;
  ExprId node(ModelExpression expression); ExprId node(ExprKind k, SourceRange r, std::string v = {}, QualifiedName n = {}, std::vector<ExprId> ops = {}) { return node(makeExpr(k, r, std::move(v), std::move(n), std::move(ops))); }
  void syntaxNode();
  void requireScalar(ExprId expression);
  void groupingClause(ModelStatement &);
  std::size_t groupingSetCount_=0,groupingReferenceCount_=0;
  // Some enclosing productions own COLLATE at the outer expression boundary
  // (such as a conflict index key and a column definition with DEFAULT).
  ExprId expression(int minimumPrecedence = 0, bool postgresqlRestricted = false,
                    bool enclosingCollation = false);
  std::optional<std::size_t> qualifyComparison_;
  ExprId starRocksQualify(const ModelStatement &);
  QualifiedName collationName();
  ExprId postgresIndexExpression();
  ConflictTarget<QualifiedName>::Option postgresIndexOption(bool storage);
  std::vector<ConflictTarget<QualifiedName>::Option> postgresIndexOptions(
      bool storage, std::string_view vectorMethod = {});
  int collationPrecedence() const;
  std::optional<ExprId> timeZoneSuffix(ExprId, std::size_t begin, int minimum);
  ExprId mySqlUtcCast(ExprId, std::size_t begin);
  int mysqlExpressionLevel(ExprId) const;
  int postgresqlNonAssociativeLevel(ExprId) const;
  ExprId primary();
  ExprId mySqlLiteral(std::string introducer = {});
  ExprId sqlServerJsonScalarCall(QualifiedName, std::size_t begin, const SqlServerJsonScalar &);
  ExprId sqlServerJsonConstructor(QualifiedName, std::size_t begin, SqlServerJsonSyntax);
  ExprId sqlServerFullTextPredicate(QualifiedName, std::size_t begin);
  ExprId sqlServerStringAgg(QualifiedName, std::size_t begin);
  std::optional<ExprId> db2OrderOf(bool inWindow);
  std::optional<ExprId> readDb2Register();
  std::optional<Db2BusinessPortion> db2WritePortion();
  ExprId sqlServerFullTextSearchTerm();
  ExprId sqlServerFullTextLanguageTerm();
  void sqlServerFullTextTableArguments(SqlServerTableFunctionSyntax &);
  ExprId mySqlJsonCall(QualifiedName, std::size_t begin, const MySqlJsonFunction &);
  ExprId mySqlJsonValue(QualifiedName, std::size_t begin);
  ExprId sqlTrim(std::size_t begin); ExprId postgresKeywordFunction(QualifiedName name, std::size_t begin, std::string_view word);
  ExprId mySqlFullTextSearch();
  ExprId postgresJsonFunction(QualifiedName, std::size_t begin);
  void notePostgresJson(PostgresJsonCompletion, std::initializer_list<const char *> = {});
  PostgresJsonFormat postgresJsonFormat();
  ExprId postgresJsonPredicate(ExprId, std::size_t, bool);
  PostgresJsonWrapper postgresJsonWrapper();
  PostgresJsonQuotes postgresJsonQuotes();
  bool postgresJsonBehaviorAhead() const;
  PostgresJsonBehavior postgresJsonBehavior();
  ModelTable postgresJsonTableSource();
  std::vector<BasicPostgresJsonTableColumn<NamePart, QualifiedName>> postgresJsonTableColumns(std::size_t &);
  ExprId sqlServerConversion(std::string function, std::size_t begin);
  ExprId patternEscapeOperand(int minimum);
  ExprId functionArgument(const QualifiedName &,std::size_t index);
  ExprId callArgument(const QualifiedName &, std::size_t,
                      std::unordered_set<std::string> &named, bool procedure, bool remote = false);
  const RoutineDefinition *oracleAssociativeType(const QualifiedName &) const;
  ExprId oracleAssociativeExpression(QualifiedName, std::size_t, const RoutineDefinition &);
  ExprId oracleAssociativeIterator(const RoutineDefinition &, bool indexedChoices);
  void noteOracleIteratorLocals();
  std::uint32_t oracleIteratorReference(const QualifiedName &) const;
  struct OracleIteratorScope {
    const OracleAssociativeIteration::Iterand *binding;
    std::shared_ptr<const TableDefinition> record;
    SourceRange query;
  };
  std::vector<OracleIteratorScope> oracleIteratorScopes_;
  std::uint32_t nextOracleIteratorSymbol_ = 0;
  bool typedLiteralAhead() const;
  ExprId typedLiteral();
  Token googleSqlLiteralChunks(bool typed = false);
  ExprId googleSqlArrayConstructor();
  ExprId googleSqlUnnestArgument();
  ExprId warehouseStructConstructor();
  bool intervalAhead() const;
  ExprId intervalExpression();
  IntervalSpec trinoIntervalQualifier();
  IntervalUnit mySqlIntervalUnit();
  ExprId extractExpression();
  void intervalTypeTail(BasicTypeSpec<std::vector<std::string>> &);
  bool oracleWindowValueArgument_ = false;
  bool windowProbeHere(std::size_t ahead = 0) const;
  void noteWindowModifiers(std::initializer_list<const char *>);
  bool windowNullTreatmentAhead() const;
  WindowNullTreatmentSyntax readWindowNullTreatment();
  std::pair<std::optional<WindowNullTreatmentSyntax>, std::optional<WindowValuePositionSyntax>>
  windowCallModifiers(ExprId base);
  ExprId window(ExprId);
  ExprId oracleListAgg(QualifiedName, std::size_t begin);
  ExprId mysqlOrderedAggregate(QualifiedName, std::size_t begin, bool jsonArray);
  struct PendingWindow {
    WindowSpec spec;
    std::vector<ExprId> keys;
    std::optional<NamePart> parent;
    std::optional<WindowSource> source = {}; bool pureAlias = false;
  };
  struct WindowReference {
    ExprId expression;
    PendingWindow window;
    bool copy;
  };
  struct WindowScope {
    std::map<std::string, PendingWindow> definitions;
    std::vector<NamePart> names;
    std::vector<WindowReference> references;
  };
  std::vector<std::unique_ptr<WindowScope>> windowScopes_;
  std::size_t expandedWindowOperands_ = 0;
  PendingWindow windowBody();
  bool namedWindowsAllowed() const;
  void requireNamedWindows() const;
  std::string windowName(const NamePart &) const;
  bool deferWindowError(DiagnosticCode,SourceRange,std::string);
  PendingWindow inheritWindow(PendingWindow, const PendingWindow &);
  void windowClause(ModelStatement &);
  void resolveWindows(ModelStatement &);
  ExprId mySqlCharsetConversion(ExprId base, std::size_t begin, BasicTypeSpec<std::vector<std::string>> type);
  ExprId castType(ExprId base, std::size_t begin,
                  bool closeParenthesis = false);
  QueryId nestedQuery();
  ExprId caseExpression(std::size_t begin);
  struct DmlGrammar {
    bool mysql = false, updateFrom = false, deleteUsing = false;
    bool conflict = false, returning = false, returningInto = false;
    bool output = false, defaultValues = true, multiValues = true;
    bool leadingWith = true, qualifiedAssignment = false;
    bool naturalUsing = true, defaultExpression = true;
    bool insertTargetAlias = false, openGaussDuplicateKey = false;
    bool cockroachUpsert = false, returningNothing = false;
    bool deleteFromOptional = false, deleteSecondFrom = false;
  };
  virtual DmlGrammar dmlGrammar() const = 0;
  struct DdlGrammar {
    bool mysql = false, oracle = false, postgres = false, sqlserver = false,
         sqlite = false, tidb = false, oceanbase = false, h2 = false;
  };
  virtual DdlGrammar ddlGrammar() const = 0;
  virtual void validateDialectStatement(const ModelStatement &) {}
  void finishDialectStatement(ModelStatement & s) { if (hooks_.stmt.finishDialectStatement) hooks_.stmt.finishDialectStatement(*this, s); }
  void beforeStatementParsed() { if (hooks_.stmt.beforeStatementParsed) hooks_.stmt.beforeStatementParsed(*this); }
  void afterStatementParsed(const ModelStatement & s) { if (hooks_.stmt.afterStatementParsed) hooks_.stmt.afterStatementParsed(*this, s); }
  ModelStatement inspectionStatement() { return hooks_.stmt.inspectionStatement ? hooks_.stmt.inspectionStatement(*this) : defaultInspectionStatement(); }
  ModelStatement defaultInspectionStatement();
  ModelStatement tableLockStatement();
  ModelStatement mysqlSessionLocks();
  ModelStatement mysqlHandler();
  ModelStatement rowPolicyStatement();
  ModelStatement h2Explain();
  bool mysqlExplainAhead() const;
  bool mysqlSetVariablesAhead() const;
  ModelStatement mysqlSetVariables();
  ModelStatement mysqlLoadStatement();
  MySqlFileFormat mysqlFileFormat();
  bool mysqlFileOutputAhead() const;
  void mysqlSelectFileOutput(ModelStatement &, MySqlFileOutputPlacement);
  bool mySqlSelectIntoAhead() const;
  MySqlIntoPlacement mySqlSelectDestination(ModelStatement &, MySqlIntoPlacement);
  ModelStatement mysqlSignalStatement();
  ModelStatement mysqlExplain();
  bool oceanBaseExplainAhead() const;
  ModelStatement oceanBaseExplain();
  ModelStatement tiDbExplain();
  bool tiDbExplainAhead() const;
  ModelStatement tiDbIndexAdvisor();
  std::optional<H2RowFunctionKind> h2RowFunctionAhead() const;
  ModelTable h2RowFunctionSource(JoinKind, H2RowFunctionKind);
  ModelStatement h2CallTable();
  ModelStatement postgresExplain();
  bool dialectExplainAhead() const { return hooks_.stmt.dialectExplainAhead && hooks_.stmt.dialectExplainAhead(*this); }
  ModelStatement dialectExplain() { return hooks_.stmt.dialectExplain ? hooks_.stmt.dialectExplain(*this) : defaultDialectExplain(); }
  ModelStatement defaultDialectExplain();
  ModelStatement tiDbRecovery();
  ModelStatement postgresPrepared();
  bool dialectPreparedAhead() const { return hooks_.stmt.dialectPreparedAhead && hooks_.stmt.dialectPreparedAhead(*this); }
  ModelStatement dialectPrepared() { return hooks_.stmt.dialectPrepared ? hooks_.stmt.dialectPrepared(*this) : defaultDialectPrepared(); }
  ModelStatement defaultDialectPrepared();
  ModelStatement postgresCursor();
  bool sqlServerCursorAhead() const;
  ModelStatement sqlServerCursor();
  bool sqlServerLocalVariableAhead(std::size_t offset = 0) const;
  bool sqlServerScalarStatementAhead() const;
  bool postgresRoleAhead() const;
  ModelStatement postgresRoleStatement();
  bool oracleSynonymAhead() const;
  bool oracleDatabaseLinkAhead() const;
  bool postgresForeignDataAhead() const;
  bool postgresEventTriggerAhead() const;
  bool oracleStorageAhead() const;
  ModelStatement oracleStorageStatement();
  OracleStorageSize oracleStorageSize(bool allowZero = false);
  OracleFileAutoextend oracleFileAutoextend();
  std::vector<OracleStorageFile> oracleStorageFiles();
  OracleFileReference oracleStorageFileReference();
  void oracleCreateStorage(ModelOracleStorage &);
  void oracleAlterStorage(ModelOracleStorage &);
  ModelStatement oracleSynonymStatement();
  ModelStatement oracleDatabaseLinkStatement();
  ModelStatement postgresForeignDataStatement();
  ModelStatement postgresEventTriggerStatement();
  void postgresCreateForeignTable(ModelDdl &);
  std::vector<PgForeignOption> postgresForeignOptions(bool edit);
  std::string oracleDatabaseLinkName(const OracleDatabaseLinkOptions *ddl = nullptr);
  QualifiedName oracleQualifiedLinkSuffix();
  std::shared_ptr<const OracleDatabaseLinkReference> damengModuleLink();
  OracleDatabaseLinkReference oracleLinkSuffix();
  std::shared_ptr<const OracleDatabaseLinkReference> oracleRemoteInvocation(
      const QualifiedName &, std::vector<ExprId> &, bool procedure);
  void oracleDatabaseLinkReference(ModelTable &);
  ModelOracleDatabaseLink::Identity oracleLinkIdentity(bool credential);
  bool mySqlAccountAhead() const;
  ModelStatement mySqlAccountStatement();
  bool mySqlReplicationAhead() const;
  ModelStatement mySqlReplicationStatement();
  std::optional<SqlServerScalarOperator> sqlServerScalarOperatorAhead(std::size_t offset) const;
  SqlServerScalarName sqlServerScalarName();
  std::shared_ptr<const ModelSqlServerScalarAssignment> sqlServerScalarAssignment();
  bool sqlServerXmlModifyAhead() const;
  ExprId sqlServerXmlModifyArgument(std::optional<SourceRange> receiver = {});
  ModelStatement sqlServerScalarStatement();
  bool sqlServerTableDeclarationAhead() const;
  bool sqlServerTableVariableName(ModelTable &, NameCompletionKind);
  ModelStatement sqlServerTableDeclaration();
  void sqlServerTableDefinition(ModelDdl &, bool userDefinedType);
  BasicSqlServerLocalIndex<std::string> sqlServerLocalIndex(const ModelDdl &, std::optional<std::size_t> column = {});
  SqlServerHashBuckets sqlServerHashBuckets();
  bool sqlServerLocalTableDefinition_ = false;
  void oracleErrorLogging(ModelStatement &);
  ModelStatement oracleMultiInsert();
  ModelStatement pragmaStatement() { return hooks_.stmt.pragmaStatement ? hooks_.stmt.pragmaStatement(*this) : defaultPragmaStatement(); }
  ModelStatement defaultPragmaStatement();
  ModelStatement sqliteMaintenanceStatement();
  ModelStatement vacuumStatement() { return hooks_.stmt.vacuumStatement ? hooks_.stmt.vacuumStatement(*this) : defaultVacuumStatement(); }
  ModelStatement defaultVacuumStatement();
  ModelStatement postgresMaintenanceStatement() { return hooks_.stmt.postgresMaintenanceStatement ? hooks_.stmt.postgresMaintenanceStatement(*this) : defaultPostgresMaintenanceStatement(); }
  ModelStatement defaultPostgresMaintenanceStatement();
  ModelStatement postgresPublicationStatement() { return hooks_.stmt.postgresPublicationStatement ? hooks_.stmt.postgresPublicationStatement(*this) : defaultPostgresPublicationStatement(); }
  ModelStatement defaultPostgresPublicationStatement();
  ModelStatement postgresSubscriptionStatement() { return hooks_.stmt.postgresSubscriptionStatement ? hooks_.stmt.postgresSubscriptionStatement(*this) : defaultPostgresSubscriptionStatement(); }
  ModelStatement defaultPostgresSubscriptionStatement();
  const QualifiedName *postgresPublicationFilterTable_ = nullptr;
  ModelStatement copyStatement() { return hooks_.stmt.copyStatement ? hooks_.stmt.copyStatement(*this) : defaultCopyStatement(); }
  ModelStatement defaultCopyStatement();
  void createVirtualTable(ModelDdl & ddl) { return hooks_.ddl.createVirtualTable ? hooks_.ddl.createVirtualTable(*this, ddl) : defaultCreateVirtualTable(ddl); }
  void defaultCreateVirtualTable(ModelDdl & ddl);
  TriggerDefiner storedObjectDefiner();
  RoleAccount mySqlRoleAccount(bool allowCurrentUser = false);
  ModelStatement triggerStatement() { return hooks_.stmt.triggerStatement ? hooks_.stmt.triggerStatement(*this) : defaultTriggerStatement(); }
  ModelStatement defaultTriggerStatement();
  ModelStatement packageStatement() { return hooks_.stmt.packageStatement ? hooks_.stmt.packageStatement(*this) : defaultPackageStatement(); }
  ModelStatement defaultPackageStatement();
  ModelStatement compatiblePackageStatement();
  BasicTypeSpec<std::vector<std::string>> typeSpec(bool literalName=false);
  void typePrefix(BasicTypeSpec<std::vector<std::string>> & t) { if (hooks_.type.typePrefix) hooks_.type.typePrefix(*this, t); }
  virtual bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) { return false; }
  bool warehouseAngleTypeArguments(BasicTypeSpec<std::vector<std::string>> &);
  bool wrappedArrayType(BasicTypeSpec<std::vector<std::string>> &);
  bool allowsNumericTypeModifier(const BasicTypeSpec<std::vector<std::string>> & t, std::string_view m) const { return hooks_.type.allowsNumericTypeModifier ? hooks_.type.allowsNumericTypeModifier(*this, t, m) : false; }
  virtual void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) {}
  void tableOptions(ModelDdl &);
  bool mysqlEngineOrCommentOption(ModelDdl &);
  bool mysqlStorageOption(ModelDdl &);
  BasicSpannerInterleave<std::vector<std::string>> spannerInterleaveClause();
  void noteSpannerTtlColumns(const ModelDdl &);
  void spannerKeyword(std::string_view keyword, std::size_t ahead = 0);
  void createDdl(ModelStatement &, ModelDdl &);
  virtual void tableStorePrefix(ModelDdl &) {}
  bool allowsGlobalTemporaryTables() const { return caps_.allowsGlobalTemporaryTables; }
  bool allowsCreateOrReplace(ObjectKind kind) const { return hooks_.ddl.allowsCreateOrReplace ? hooks_.ddl.allowsCreateOrReplace(*this, kind) : false; }
  BasicTableIndex<std::string> tableIndex(const ModelDdl &owner,
                                      bool *ifNotExists = nullptr);
  virtual bool customTableElement(ModelDdl &) { return false; }
  bool customInlineIndexAhead(std::size_t offset = 0) const { return hooks_.ddl.customInlineIndexAhead ? hooks_.ddl.customInlineIndexAhead(*this, offset) : false; }
  BasicTableIndex<std::string> customInlineIndex(const ModelDdl & ddl) { return hooks_.ddl.customInlineIndex ? hooks_.ddl.customInlineIndex(*this, ddl) : BasicTableIndex<std::string>{}; }
  void customIndexTail(ModelDdl & ddl) { if (hooks_.ddl.customIndexTail) hooks_.ddl.customIndexTail(*this, ddl); }
  BasicTablePartition<std::string> mysqlPartitionSpec(bool temporary);
  BasicConstraint<std::string, std::vector<std::string>>
  constraintSpec(std::optional<NamePart> column = {});
  bool constraintStart() const;
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> & c) { return hooks_.ddl.customConstraintColumns ? hooks_.ddl.customConstraintColumns(*this, c) : false; }
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> & c) { if (hooks_.ddl.customConstraintTail) hooks_.ddl.customConstraintTail(*this, c); }
  bool takeGlobalIndexPrefix(ModelDdl & ddl) { return hooks_.ddl.takeGlobalIndexPrefix ? hooks_.ddl.takeGlobalIndexPrefix(*this, ddl) : false; }
  virtual bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) { return false; }
  void columnTypeOptions(BasicColumnSpec<std::string, std::vector<std::string>> & c) { if (hooks_.ddl.columnTypeOptions) hooks_.ddl.columnTypeOptions(*this, c); }
  bool customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> & c) { return hooks_.ddl.customColumnGeneration ? hooks_.ddl.customColumnGeneration(*this, c) : false; }
  bool customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> & c) { return hooks_.ddl.customColumnType ? hooks_.ddl.customColumnType(*this, c) : false; }
  bool customGeneratedAs(BasicColumnSpec<std::string, std::vector<std::string>> & c, IdentityKind k) { return hooks_.ddl.customGeneratedAs ? hooks_.ddl.customGeneratedAs(*this, c, k) : false; }
  bool supportsGeneratedIdentity() const { return caps_.supportsGeneratedIdentity || ddlGrammar().postgres || ddlGrammar().oracle || ddlGrammar().h2; }
  bool customIdentityOptions(BasicColumnSpec<std::string, std::vector<std::string>> & c) { return hooks_.ddl.customIdentityOptions ? hooks_.ddl.customIdentityOptions(*this, c) : false; }
  virtual bool customTableOption(ModelDdl &) { return false; }
  void createTableQueryTail(ModelDdl & ddl) { return hooks_.ddl.createTableQueryTail ? hooks_.ddl.createTableQueryTail(*this, ddl) : defaultCreateTableQueryTail(ddl); }
  void defaultCreateTableQueryTail(ModelDdl & ddl);
  void materializedViewQueryTail(ModelDdl & ddl) { return hooks_.ddl.materializedViewQueryTail ? hooks_.ddl.materializedViewQueryTail(*this, ddl) : defaultMaterializedViewQueryTail(ddl); }
  void defaultMaterializedViewQueryTail(ModelDdl & ddl);
  std::optional<NativeUpsertMode> nativeUpsertMode() const { return hooks_.stmt.nativeUpsertMode ? hooks_.stmt.nativeUpsertMode(*this) : std::nullopt; }
  void nativeUpsertTail(ModelStatement & s) { if (hooks_.stmt.nativeUpsertTail) hooks_.stmt.nativeUpsertTail(*this, s); }
  void assignments(std::vector<Assignment> &out, bool qualified, const ModelTable *target = nullptr,
                   bool updateSet = false);
  BasicColumnSpec<std::string, std::vector<std::string>>
  columnSpec(bool allowMissingType = false, bool postgresForeign = false);
  void dorisColumnRole(BasicColumnSpec<std::string, std::vector<std::string>> &);
  void dorisColumnChange(const QualifiedName &, BasicAlterAction<std::string, std::vector<std::string>> &,
                         std::optional<SourceRange> group = {});
  void layoutKeyColumns(const ModelDdl &ddl, std::vector<std::string> &columns) { if (hooks_.ddl.layoutKeyColumns) { hooks_.ddl.layoutKeyColumns(*this, ddl, columns); return; } std::vector<NamePart> raw; columnList(raw); columns = canon(raw); }
  bool vendorTableOption(ModelDdl &);
  void olapProperties(std::vector<std::pair<std::string, std::string>> &,
                      std::vector<SourceRange> *ranges = nullptr,
                      std::optional<DorisIndexType> method = {},
                      std::optional<InspectionKind> policy = {});
  std::optional<BasicRoutineIdentity<NamePart, QualifiedName>> routineIdentity(const QualifiedName &, ObjectKind);
  void validateColumnType(const BasicTypeSpec<std::vector<std::string>> & type) { if (hooks_.ddl.validateColumnType) hooks_.ddl.validateColumnType(*this, type); }
  ModelStatement statement(bool nested = false);
  virtual std::optional<ModelStatement> dialectStatement() { return std::nullopt; }
  friend struct DialectAstParser;
  void ifNotExists(ModelDdl &); void ifExists(ModelDdl &);
  std::uint64_t ddlUnsignedInteger(); ExprId sequenceIntegerLiteral(bool allowSign);
  bool damengAutoIncrementOption(ModelDdl &); ExprId quantifiedLikePatterns(std::size_t begin, ExprId left, const std::string &op, bool negated);
  virtual ExprId specializedValue() { return 0; }
  virtual ExprId postfix(ExprId base);
  ExprId dialectPredicate(ExprId lhs, int minPrec) { return hooks_.expr.dialectPredicate ? hooks_.expr.dialectPredicate(*this, lhs, minPrec) : 0; }
  void dmlTop(ModelStatement & s) { return hooks_.stmt.dmlTop ? hooks_.stmt.dmlTop(*this, s) : defaultDmlTop(s); }
  void defaultDmlTop(ModelStatement & s);
  void dialectTableHints() { if (hooks_.ddl.dialectTableHints) hooks_.ddl.dialectTableHints(*this); }
  void dialectInsertSourcePrefix(ModelStatement & s) { if (hooks_.stmt.dialectInsertSourcePrefix) hooks_.stmt.dialectInsertSourcePrefix(*this, s); }
  bool dialectInsertValues(ModelStatement & s) { return hooks_.stmt.dialectInsertValues ? hooks_.stmt.dialectInsertValues(*this, s) : false; }
  ModelStatement h2MergeInto(bool replace = false);
  const ModelTable *h2DuplicateKeyTarget_ = nullptr;
  bool specializedSelect(ModelStatement & s) { return hooks_.query.specializedSelect ? hooks_.query.specializedSelect(*this, s) : false; }
  void selectBeforeQuantifier(ModelStatement & s) { if (hooks_.query.selectBeforeQuantifier) hooks_.query.selectBeforeQuantifier(*this, s); }
  virtual void selectPrefix(ModelStatement &statement);
  void selectAfterProjections(ModelStatement & s, bool b) { if (hooks_.query.selectAfterProjections) hooks_.query.selectAfterProjections(*this, s, b); }
  void projections(std::vector<ModelProjection> &, bool selectList = false, bool nested = false);
  bool customWildcardProjection(ModelProjection & p, std::size_t o) { return hooks_.query.customWildcardProjection ? hooks_.query.customWildcardProjection(*this, p, o) : false; }
  bool historicalReadAhead() const { return hooks_.query.historicalReadAhead ? hooks_.query.historicalReadAhead(*this) : false; }
  void historicalReadClause(ModelStatement & s) { if (hooks_.query.historicalReadClause) hooks_.query.historicalReadClause(*this, s); }
  RelationId relation(ModelStatement &, ModelRelation);
  void afterSelectFrom(ModelStatement & s) { if (hooks_.query.afterSelectFrom) hooks_.query.afterSelectFrom(*this, s); }
  bool dialectGroupingClause(ModelStatement & s) { return hooks_.query.dialectGroupingClause ? hooks_.query.dialectGroupingClause(*this, s) : false; }
  void beforeSelectHaving(ModelStatement & s) { if (hooks_.query.beforeSelectHaving) hooks_.query.beforeSelectHaving(*this, s); }
  void fromPrimarySuffix(ModelTable & t) { if (hooks_.query.fromPrimarySuffix) hooks_.query.fromPrimarySuffix(*this, t); }
  std::optional<JoinKind> dialectJoinOperator(ModelRelation & r) { return hooks_.query.dialectJoinOperator ? hooks_.query.dialectJoinOperator(*this, r) : std::nullopt; }
  void beforeJoinCondition(ModelRelation & r) { if (hooks_.query.beforeJoinCondition) hooks_.query.beforeJoinCondition(*this, r); }
  bool dialectJoinCondition(ModelRelation & r) { return hooks_.query.dialectJoinCondition ? hooks_.query.dialectJoinCondition(*this, r) : false; }
  void distinctOnClause(ModelStatement &);
  void hierarchyClause(ModelStatement & s) { if (hooks_.query.hierarchyClause) hooks_.query.hierarchyClause(*this, s); }
  void rowPreferenceClause(ModelStatement & s) { if (hooks_.query.rowPreferenceClause) hooks_.query.rowPreferenceClause(*this, s); }
  void selectAfterBody(ModelStatement & s) { if (hooks_.query.selectAfterBody) hooks_.query.selectAfterBody(*this, s); }
  void beforeSelectOrder(ModelStatement & s) { if (hooks_.query.beforeSelectOrder) hooks_.query.beforeSelectOrder(*this, s); }
  virtual void pagination(ModelStatement &statement);
  void lockingRead(ModelStatement & s) { if (hooks_.query.lockingRead) hooks_.query.lockingRead(*this, s); }
  RowLockStrength postgresRowLockStrength();
  void queryOutputTail(ModelStatement & s) { if (hooks_.query.queryOutputTail) hooks_.query.queryOutputTail(*this, s); }
  virtual void queryTail(ModelStatement &s) { pagination(s); lockingRead(s); }
  bool tableAliasWithAS() const { return caps_.tableAliasWithAS; }
  bool postgresOracleInlinePartitionAhead() const;
  virtual bool customAliasBoundary() const { return false; }
  void namedTableReference(ModelTable & t, bool allowWildcard, NameCompletionKind kind) { return hooks_.query.namedTableReference ? hooks_.query.namedTableReference(*this, t, allowWildcard, kind) : defaultNamedTableReference(t, allowWildcard, kind); }
  void defaultNamedTableReference(ModelTable & t, bool allowWildcard, NameCompletionKind kind);
  void tableRevision(ModelTable & t, bool rowSource) { if (hooks_.query.tableRevision) hooks_.query.tableRevision(*this, t, rowSource); }
  void tableRevisionAfterAlias(ModelTable & t, bool rowSource) { if (hooks_.query.tableRevisionAfterAlias) hooks_.query.tableRevisionAfterAlias(*this, t, rowSource); }
  bool dialectRowSourceAhead() const { return hooks_.query.dialectRowSourceAhead ? hooks_.query.dialectRowSourceAhead(*this) : false; }
  ModelTable dialectRowSource() { return hooks_.query.dialectRowSource ? hooks_.query.dialectRowSource(*this) : defaultDialectRowSource(); }
  ModelTable defaultDialectRowSource();
  std::optional<ModelTable> dialectLateralJoin() { return hooks_.query.dialectLateralJoin ? hooks_.query.dialectLateralJoin(*this) : std::nullopt; }
  void implicitRowSource(ModelTable & t, const std::unordered_set<std::string> & seen) { if (hooks_.query.implicitRowSource) hooks_.query.implicitRowSource(*this, t, seen); }
  ModelStatement update() { return hooks_.stmt.update ? hooks_.stmt.update(*this) : defaultUpdate(); }
  ModelStatement defaultUpdate();
  void columnList(std::vector<NamePart> &, bool declareAliases = false); void columnList(std::vector<std::string> &out, bool declareAliases = false) { std::vector<NamePart> raw; columnList(raw, declareAliases); out = canon(raw); }
  void writeValues(ModelStatement &, bool allowEmpty, bool multiple, bool explicitRow = false);
  void valueRows(ModelStatement &);
  void returning(ModelStatement &);
  IdentityOverride identityOverrideClause();
  struct SelectWith {
    std::size_t begin;
    bool recursive;
    std::vector<ModelStatement::CTE> ctes;
  };
  ModelStatement select(bool nested = false, bool embedded = false,
                   bool setOperand = false, bool mysqlParenthesizedResult = false,
                   std::size_t mySqlCteBase = std::string::npos, std::optional<SelectWith> prefix = {},
                   bool setDestinationAllowed = false);
  QueryId storeQuery(ModelStatement &&);
  bool queryAhead(std::size_t ahead = 0) const;
  bool mysqlParenthesizedScalarQueryAhead();
  std::optional<NamePart> alias(bool table);
  bool fullJoin() const { return caps_.fullJoin; }
  bool nullOrdering() const { return caps_.nullOrdering; }
  std::string_view requiredFromMessage() const { return hooks_.query.requiredFromMessage ? hooks_.query.requiredFromMessage(*this) : std::string_view{}; }
  virtual std::pair<std::string, int> binaryOperator() const;
  int precedence(std::string_view op) const { return hooks_.expr.precedence ? hooks_.expr.precedence(*this, op) : defaultPrecedence(op); }
  int defaultPrecedence(std::string_view op) const;
  void limitOffset(ModelStatement &statement, bool comma, bool all);
  void offsetFetch(ModelStatement &statement, bool requireOrder);
  void orderBy(ModelStatement &);
  OrderItem orderItem();
  ExprId arrayConstructor(bool named);
  ExprId limitValue() { return hooks_.query.limitValue ? hooks_.query.limitValue(*this) : defaultLimitValue(); }
  ExprId defaultLimitValue();

private:
  bool callAhead() const { return hooks_.stmt.callAhead ? hooks_.stmt.callAhead(*this) : at("CALL"); }
  ModelStatement callStatement() { return hooks_.stmt.callStatement ? hooks_.stmt.callStatement(*this) : defaultCallStatement(); }
  ModelStatement defaultCallStatement();
  ModelStatement sqlServerExecuteStatement();
  void sqlServerDynamicCallHeader(ModelStatement &);
  std::vector<SqlServerResultDefinition> sqlServerResultDefinitions();
  ModelStatement sqlServerUpdateStatistics();
  ModelStatement sqlServerCreateStatistics();
  ModelStatement sqlServerDropStatistics();
  QualifiedName sqlServerStatisticsName(std::size_t maximum);
  void sqlServerStatisticsOptions(std::vector<SqlServerStatisticsOption> &, bool create);
  void sqlServerStatisticsKeywords(std::initializer_list<std::string_view>);
  ModelStatement postgresStatisticsStatement();
  bool transactionAhead() const;
  bool sessionStatementAhead() const { return hooks_.stmt.sessionStatementAhead && hooks_.stmt.sessionStatementAhead(*this); }
  bool privilegeStatementAhead() const { return hooks_.stmt.privilegeStatementAhead && hooks_.stmt.privilegeStatementAhead(*this); }
  ModelStatement privilegeStatement() { return hooks_.stmt.privilegeStatement ? hooks_.stmt.privilegeStatement(*this) : defaultPrivilegeStatement(); }
  ModelStatement defaultPrivilegeStatement();
  ModelStatement sessionStatement() { return hooks_.stmt.sessionStatement ? hooks_.stmt.sessionStatement(*this) : defaultSessionStatement(); }
  ModelStatement defaultSessionStatement();
protected:
  void beforeWriteReturning(ModelStatement & s) { if (hooks_.stmt.beforeWriteReturning) hooks_.stmt.beforeWriteReturning(*this, s); }
private:
  void writeStatementTail(ModelStatement & s) { if (hooks_.stmt.writeStatementTail) hooks_.stmt.writeStatementTail(*this, s); }
  void oracleTransactionOptions(ModelTransaction &);
  ModelStatement oracleSessionStatement();
  ModelStatement oracleRoutineAlter();
  ModelStatement transactionStatement();
  bool setTransactionCharacteristicsAhead() const { return hooks_.stmt.setTransactionCharacteristicsAhead && hooks_.stmt.setTransactionCharacteristicsAhead(*this); }
  bool dialectTransactionCharacteristic(ModelTransaction & t) { return hooks_.stmt.dialectTransactionCharacteristic ? hooks_.stmt.dialectTransactionCharacteristic(*this, t) : false; }
  void noteTransactionOptions(const ModelTransaction & t) { if (hooks_.stmt.noteTransactionOptions) hooks_.stmt.noteTransactionOptions(*this, t); }
  void transactionCharacteristics(ModelTransaction &, bool start);
  ModelStatement preparedStatement();
  ModelStatement roleStatement();
  ModelTable jsonTableSource();
  bool sqliteJsonWalkAhead() const;
  ModelTable sqliteJsonWalkSource();
  bool sqlServerTableFunctionAhead() const;
  ModelTable sqlServerTableFunctionSource();
  enum class SqlServerHintSite { From, Insert, Update, Delete, Merge };
  bool sqlServerLegacyHintAhead(std::size_t = 0) const;
  void sqlServerTableHints(ModelTable &, SqlServerHintSite);
  std::vector<BasicJsonTableColumn<NamePart, QualifiedName>> jsonTableColumns(std::size_t &count);
  bool scalarWithAhead() const { return hooks_.expr.scalarWithAhead ? hooks_.expr.scalarWithAhead(*this) : false; }
  std::vector<ModelStatement::CTE> withClause(bool &recursive, std::size_t mySqlCteBase = std::string::npos,
                                                std::vector<BasicClickHouseScalar<std::string>> *scalars = nullptr);
  void postgresCteTraversal(ModelStatement::CTE &);
  bool duckDbLambdaAhead() const;
  std::uint32_t lambdaReference(const QualifiedName &) const;
  void noteLambdaLocals();
  using LambdaScope = std::vector<DuckDbLambdaParameter<NamePart>>;
  std::vector<LambdaScope> lambdaScopes_;
  std::uint32_t nextLambdaSymbol_ = 0;
  bool duckDbColumnLambdaBody_ = false;
  std::size_t lambdaVisibleFrom_ = 0;
  QueryId nestedCteBody();
  QueryId fabricCteBody();
  QueryId postgresCteBody();
  bool derivedTableAhead();
  bool tableQueryAhead(std::size_t ahead = 0) const;
  bool valuesQueryAhead(std::size_t ahead = 0) const;
  int setPrecedence() const;
  void setTail(ModelStatement &, int, bool mysqlOuterResult, std::size_t mySqlCteBase, bool setDestinationAllowed);
  ModelStatement ddl();
  void duckDbCreateMacro(ModelStatement &, ModelDdl &);
  void duckDbDropMacro(ModelDdl &);
  ObjectKind objectKind();
  void postgresCreateType(ModelDdl &); void postgresExcludeConstraint(BasicConstraint<std::string, std::vector<std::string>> &, BasicPgConstraintDetails<std::string> &);
  ColumnVisibility columnVisibility();
  void referenceTail(BasicConstraint<std::string, std::vector<std::string>> &);
  void postgresKeyColumns(std::vector<NamePart> &, std::optional<SourceRange> &temporal, bool foreign); bool postgresCtasColumnListAhead() const;
  void oracleDomainIndex(ModelDdl &);
  void oracleModifyConstraint(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
  void oracleIndexDdl(ModelDdl &, OracleIndexOperation);
  std::optional<ModelOracleIndex::Option> oracleIndexOption(OracleIndexOperation, bool subpartition);
  void oraclePartitionSpec(ModelDdl &);
  bool oraclePartitionAlter(ModelDdl &);
  bool oraclePartitionTableAlter(ModelStatement &, ModelDdl &);
  OraclePartitionBound oraclePartitionDatum(bool maximumAllowed);
  std::vector<OraclePartitionBound> oraclePartitionTuple(bool maximumAllowed);
  std::vector<std::vector<OraclePartitionBound>> oraclePartitionListValues(bool grouped, std::size_t keyWidth = 1);
  OraclePartitionKey<NamePart> oraclePartitionKey(const ModelDdl &, bool subpartition);
  OraclePartitionDescriptor<NamePart> oraclePartitionDescriptor(const OraclePartitionKey<NamePart> &,
                                                                 bool subpartition, bool named);
  OraclePartitionQuantity<NamePart> oraclePartitionQuantity();
  void consumeDamengPartitionStorage();
  std::vector<NamePart> oraclePartitionTablespaces();
  IndexElement mysqlIndexKey(const ModelDdl & owner, bool special, bool alter, bool alreadyMultiValued) { return hooks_.ddl.mysqlIndexKey ? hooks_.ddl.mysqlIndexKey(*this, owner, special, alter, alreadyMultiValued) : defaultMysqlIndexKey(owner, special, alter, alreadyMultiValued); }
  IndexElement defaultMysqlIndexKey(const ModelDdl & owner, bool special, bool alter, bool alreadyMultiValued);
  ExprId tiDbIndexPredicate(const ModelDdl &owner);
  void tableIndexMethod(BasicTableIndex<std::string> &);
  bool mysqlUniqueIndexAhead(std::size_t offset = 0) const;
  void mysqlKeyOptions(BasicTableIndex<std::string> &);
  void tiDbIndexOptions(const ModelDdl &, BasicTableIndex<std::string> &);
  std::optional<MySqlIndexVisibility> mysqlIndexVisibility(bool required, bool suggest = true);
  std::optional<BasicMySqlSpecialIndex<NamePart>> mysqlSpecialIndex();
  void mysqlSpecialIndexOptions(BasicMySqlSpecialIndex<NamePart> &);
  virtual bool createDialectDdl(ModelStatement &, ModelDdl &) { return false; }
  bool createDialectNamespace(ModelDdl & ddl) { return hooks_.ddl.createDialectNamespace ? hooks_.ddl.createDialectNamespace(*this, ddl) : false; }
  void alterDialectPrefix(ModelDdl & ddl) { if (hooks_.ddl.alterDialectPrefix) hooks_.ddl.alterDialectPrefix(*this, ddl); }
  bool alterDialectTableAction(const ModelDdl & ddl, BasicAlterAction<std::string, std::vector<std::string>> & a) { return hooks_.ddl.alterDialectTableAction ? hooks_.ddl.alterDialectTableAction(*this, ddl, a) : false; }
  bool alterDialectTableOption(ModelDdl & ddl) { return hooks_.ddl.alterDialectTableOption ? hooks_.ddl.alterDialectTableOption(*this, ddl) : false; }
  virtual bool alterDialectDdl(ModelStatement &, ModelDdl &) { return false; }
  bool alterColumnTypeOption(BasicAlterAction<std::string, std::vector<std::string>> & a) { return hooks_.ddl.alterColumnTypeOption ? hooks_.ddl.alterColumnTypeOption(*this, a) : false; }
  void alterDdl(ModelStatement &, ModelDdl &);
  void postgresPartitionSpec(ModelDdl &);
  void postgresInheritanceClause(ModelDdl &);
  ModelStatement refreshMaterializedView() { return hooks_.stmt.refreshMaterializedView ? hooks_.stmt.refreshMaterializedView(*this) : defaultRefreshMaterializedView(); }
  ModelStatement defaultRefreshMaterializedView();
  ModelStatement postgresExtensionStatement();
  void postgresPartitionLink(ModelDdl &, bool creating);
  bool postgresPartitionSplitMerge(ModelStatement &, ModelDdl &);
  PgPartitionBounds postgresPartitionBounds();
  bool postgresTableControl(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
  void postgresMoveAllTables(ModelDdl &);
  void mysqlViewHeader(ModelDdl &, bool altering = false);
  void oracleViewHeader(ModelDdl &);
  void oracleViewColumns(ModelDdl &, ModelOracleView &);
  void oracleViewFields(const ModelDdl &, std::vector<NamePart> &, const QualifiedName *parent = nullptr);
  void oracleViewKey(const ModelDdl &, ModelOracleView &, std::optional<NamePart> inlineAlias = {});
  void oracleViewDefinition(ModelStatement &, ModelDdl &);
  void oracleAlterView(ModelDdl &);
  bool oracleMaterializedOptions(ModelDdl &, ModelOracleView &, bool altering);
  void offerOracleViewKeywords(std::initializer_list<std::string_view>);
  void postgresCreateNamespace(ModelDdl &);
  void postgresSchemaElements(ModelPgNamespace &, const ModelDdl &);
  void postgresAlterNamespace(ModelDdl &);
  void postgresAlterType(ModelDdl &);
  PostgresEnumLabel postgresEnumLabel();
  void postgresDropDatabase(ModelDdl &);
  void postgresDatabaseOptions(ModelPgNamespace &, bool altering);
  BasicPgRoleReference<NamePart> postgresNamespaceOwner();
  PgRoleSetting postgresStoredSetting();
  void postgresViewOptions(ModelDdl &, bool altering = false);
  void postgresAlterView(ModelDdl &);
  void viewDefinition(ModelStatement &, ModelDdl &);
  void spannerViewDefinition(ModelStatement &, ModelDdl &);
  void materializedViewOptions(ModelDdl & ddl) { if (hooks_.ddl.materializedViewOptions) hooks_.ddl.materializedViewOptions(*this, ddl); }
  void sqlServerAlterIndex(ModelDdl &);
  SqlServerIndexWait sqlServerLowPriorityWait();
  void sqlServerTableSwitch(ModelDdl &);
  ModelStatement sqlServerPartitionDdl();
  void sqlServerTablePlacement(ModelDdl &);
  ExprId sqlServerPartitionValue();
  ExprId sqlServerSequenceValue();
  bool mysqlTableMaintenance(BasicAlterAction<std::string, std::vector<std::string>> &);
  ModelStatement mySqlInnoDbTablespace();
  void commentDialectTarget(ModelDdl & ddl) { if (hooks_.ddl.commentDialectTarget) hooks_.ddl.commentDialectTarget(*this, ddl); }
  bool dropDialectDdl(ModelDdl & ddl) { return hooks_.ddl.dropDialectDdl ? hooks_.ddl.dropDialectDdl(*this, ddl) : false; }
  void dropDdl(ModelDdl &);
  std::optional<ObjectKind> routineDdlObject();
  void truncateDdl(ModelDdl &);
  void renameDdl(ModelDdl &);
  void sequenceOptions(ModelDdl & ddl, bool alter = false) { return hooks_.ddl.sequenceOptions ? hooks_.ddl.sequenceOptions(*this, ddl, alter) : defaultSequenceOptions(ddl, alter); }
  void defaultSequenceOptions(ModelDdl & ddl, bool alter);
  void mysqlPartition(ModelDdl &);
  void mysqlPartitionDefinitions(std::vector<PartitionDefinition<NamePart>> &,
                                 std::optional<PartitionMethod> &, std::optional<std::size_t>,
                                 bool allowSubpartitions, bool columnList);
  bool mysqlPartitionAlter(ModelDdl &, bool afterComma = false);
  void mysqlPartitionSelection(ModelTable &);
  void oraclePartitionSelection(ModelTable &);
  bool tableIndexHintAhead() const;
  void tableIndexHints(ModelTable &, bool deleteTarget);
  PartitionValue mysqlPartitionValue(bool allowMaximum);
  void yugabytePrimaryKey(BasicConstraint<std::string, std::vector<std::string>> &);
  bool yugabyteTabletOption(ModelDdl &);
  bool yugabyteHashIndexGroup(ModelDdl &);
  bool distributionOption(ModelDdl &, bool alter = false);
  bool tiDbTtlOption(ModelDdl &, bool alter = false);
  void noteTiDbTtlOptions(const ModelDdl &);
  void tableGroupSharding(ModelDdl &);
  void requireOracleExistenceGuard(ObjectKind);
  ModelStatement merge();
  bool h2MergeUsingAhead() const;
  bool mysqlInsertRowQueryAhead() const;
  enum class InsertVerb { Insert, Replace, CockroachUpsert, NativeUpsert };
  ModelStatement insert(InsertVerb verb = InsertVerb::Insert);
  ModelStatement deleteStatement();
  ExprId assignmentValue();
  void conflict(ModelStatement &);
  struct OpenGaussConflictScope {
    const ModelTable &target;
    std::vector<ExprId> values;
  };
  OpenGaussConflictScope *openGaussConflict_ = nullptr;
  bool damengDuplicateKey_ = false;
  void conflictArm(ModelConflict &);
  void dmlTail(ModelStatement &, bool allowLimit);
  void clickHouseOrderFill(OrderItem &);
  void clickHouseInterpolate(ModelStatement &);
  bool oracleBulkSelectAhead() const;
  void oracleOutputTargets(std::vector<ExprId> &, bool collect);
  void duckDbWildcardModifiers(ModelProjection &, bool nested = false);
  ExprId duckDbColumnSelector();
  void fromClause(ModelStatement &);
  RelationId joinedTable(ModelStatement &, RelationId preceding = 0, std::unordered_set<std::string> *aliases = nullptr);
  bool sqliteJoinOperator(JoinKind &, bool &natural, bool &comma);
  RelationId tableFactor(ModelStatement &, RelationId preceding = 0, std::unordered_set<std::string> *aliases = nullptr);
  void endStatement(bool nested = false);
  void sqlServerQueryHints(ModelStatement &);

  ModelTable table(JoinKind kind, bool updateTarget=false, bool allowDeleteWildcard=false,
                    SqlServerHintSite hintSite=SqlServerHintSite::From, bool rowSource=false);
  bool pivotAhead() const;
  bool oracleFlashbackAhead() const;
  bool tiDbSnapshotAhead() const;
  void tiDbSnapshotNote(TiDbSnapshotCompletion, std::initializer_list<const char *>);
  void tiDbTableSnapshot(ModelTable &, bool beforeAlias);
  TiDbSnapshot tiDbSnapshotClause();
  bool tiDbSnapshotExpression_ = false;
  void oracleFlashbackClause(ModelTable &, bool readable);
  void pivotClause(ModelTable &);
  bool unpivotAhead() const;
  void unpivotClause(ModelTable &);
  void rowMatchClause(ModelTable &);
  PostgresRowFunction postgresRowFunctionAhead() const;
  bool postgresTableFunctionAhead() const;
  ModelTable postgresTableFunctionSource();
  bool postgresMultiUnnest(ExprId);
  ModelTable finishPostgresTableFunction(ModelTable, std::shared_ptr<ModelPostgresTableFunction>, std::size_t);
  void postgresFunctionColumns(std::vector<ModelPostgresTableFunction::Column> &, NamePart);
  ModelTable postgresFunctionSource(PostgresRowFunction);
  ClickHouseSampleRatio clickHouseSampleRatio();
};
std::unique_ptr<Parser> createParser(Compilation &compilation);
bool mysqlLoadableFunctionAhead(const std::vector<Token> &,std::size_t at);
std::optional<bool> postgresBooleanOption(std::string_view value);
std::string asciiUpper(std::string_view value);
} // namespace quesail::sql::compiler
