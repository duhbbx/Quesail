#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "parser.hpp"
#include <algorithm>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler {
bool sqlServerImplicitStatementStart(const Token &token) {
  if (token.kind != TokenKind::Word) return false;
  static const std::unordered_set<std::string> boundaries = {
      "SELECT", "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "ALTER", "DROP", "TRUNCATE",
      "DECLARE", "SET", "EXECUTE", "EXEC", "BEGIN", "COMMIT", "ROLLBACK", "SAVE", "USE",
      "GRANT", "DENY", "REVOKE", "OPEN", "CLOSE", "FETCH", "DEALLOCATE"};
  return boundaries.count(asciiUpper(token.value)) != 0;
}
void Parser::endStatement(bool nested) {
  if (at("=>")) fail("named argument association is available only inside a routine call");
  if (!nested && syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSqlServer && current().kind == TokenKind::Word) {
    if (sqlServerImplicitStatementStart(current()) || at("GO")) return;
    if (at("WITH")) fail("a SQL Server CTE must begin the batch or follow a semicolon");
  }
  if (current().kind != TokenKind::End && !at(";") && !(nested && (at(")") || (context_.options.extension == SqlExtension::CockroachDb && at("]")))))
    fail("unsupported or misplaced clause: " + current().value,
         current().kind == TokenKind::Number || current().kind == TokenKind::String ? DiagnosticCode::ExpectedToken : DiagnosticCode::UnsupportedSyntax);
}
std::vector<ModelStatement::CTE> Parser::withClause(bool &recursive, std::size_t mySqlCteBase,
                                                       std::vector<BasicClickHouseScalar<std::string>> *scalars) {
  std::vector<ModelStatement::CTE> result;
  const auto start = cursor_;
  if (!eat("WITH")) return result;
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (syn.isSqlServer && eat("XMLNAMESPACES") && eat("(")) {
    for (int d = 1; d > 0 && current().kind != TokenKind::End; take()) { if (at("(")) ++d; else if (at(")")) --d; }
    if (!eat(",")) return result;
  }
  const bool statementWith = nameCompletionProbe_ && previous().range.begin <= nameCompletionProbe_->offset &&
      (start == 0 || (tokens_[start - 1].kind == TokenKind::Symbol && tokens_[start - 1].value == ";"));
  if (mySqlCteBase != std::string::npos) completionCtes_.resize(mySqlCteBase);
  recursive = eat("RECURSIVE");
  if (recursive && !syn.supportsWithRecursive)
    fail("this dialect has no WITH RECURSIVE support in the local grammar", DiagnosticCode::UnsupportedSyntax);
  do {
    if (scalars && scalarWithAhead()) {
      if (scalars->size() >= context_.options.limits.columnsPerQuery)
        fail("scalar WITH item limit exceeded", DiagnosticCode::ResourceLimit);
      const auto begin = current().range.begin;
      const auto value = expression();
      requireScalar(value);
      expect("AS");
      const auto name = declaredAlias();
      scalars->push_back({canon(name), value, {begin, name.range.end}});
      continue;
    }
    ModelStatement::CTE cte;
    cte.origin.begin = current().range.begin;
    // WITH alone may still be followed by RECURSIVE. A column list or
    // AS after the cursor disambiguates the name declaration.
    const auto cteNamePart = (recursive || !result.empty() || at("(", 1) || at("AS", 1)) ? declaredAlias() : namePart(); cte.name = canonicalIdentifier(context_.dialect, cteNamePart.text, cteNamePart.quoted);
    if (!((lexerDialectTraits(context_.dialect).isSparkSql || dialectParserTraits(context_.dialect).hasSnowflakeParserRules) && (at("SELECT", 1) || at("WITH", 1) || at("VALUES", 1))) && eat("(")) {
      const auto colListBegin = previous().range.begin;
      do {
        const auto cp = declaredAlias(); cte.columns.push_back(canonicalIdentifier(context_.dialect, cp.text, cp.quoted)); cte.columnOrigins.push_back(cp.range);
      } while (eat(","));
      expect(")");
      if (cstRecorder_ && previous().range.end > colListBegin) cstRecorder_->recordSpan(cst::SyntaxKind::ParenthesizedGroup, {colListBegin, previous().range.end});
    }
    if (context_.options.extension == SqlExtension::DuckDb && recursive && eat("USING")) { expect("KEY"); expect("("); do { (void)expression(); } while (eat(",")); expect(")"); }
    if (!((lexerDialectTraits(context_.dialect).isSparkSql || dialectParserTraits(context_.dialect).hasSnowflakeParserRules) && at("("))) expect("AS");
    if (syn.supportsCteMaterialized) {
      if (eat("MATERIALIZED")) cte.materialization = CteMaterialization::Materialized;
      else if (eat("NOT")) {
        expect("MATERIALIZED");
        cte.materialization = CteMaterialization::NotMaterialized;
      }
    }
    const auto subBegin = current().range.begin;
    expect("(");
    const auto bodyBegin = previous().range.end;
    cte.query = nestedCteBody();
    const auto bodyEnd = current().range.begin;
    expect(")");
    if (cstRecorder_ && previous().range.end > subBegin) cstRecorder_->recordSpan(cst::SyntaxKind::SubqueryExpression, {subBegin, previous().range.end});
    postgresCteTraversal(cte); if (syn.isMariaDb && recursive && eat("CYCLE")) { CstSpanGuard cyc(*this, cst::SyntaxKind::CteSearchCycleClause, previous().range.begin); do { (void)namePart(); } while (eat(",")); expect("RESTRICT"); }
    cte.origin.end = previous().range.end;
    if (cstRecorder_ && cte.origin.end > cte.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::CteDefinition, cte.origin);
    // Keep all complete siblings, including PostgreSQL recursive forward
    // references. A nested WITH must never cut off its enclosing query.
    if (statementWith && (nameCompletionProbe_->completedCteEnd ||
        (bodyBegin <= nameCompletionProbe_->offset && nameCompletionProbe_->offset < bodyEnd)))
      nameCompletionProbe_->completedCteEnd = cte.origin.end;
    if (nameCompletionProbe_ && cte.origin.end <= nameCompletionProbe_->offset)
      completionCtes_.push_back(cte.name);
    result.push_back(std::move(cte));
  } while (eat(","));
  if (cstRecorder_ && !result.empty() && start < tokens_.size() && previous().range.end > tokens_[start].range.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::WithClause, {tokens_[start].range.begin, previous().range.end});
  return result;
}
ModelStatement Parser::defaultDialectExplain() {
  fail("EXPLAIN is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
}
ModelStatement Parser::statement(bool nested) {
  const auto begin = current().range.begin;
  bool recursive = false;
  CompletionCteScope completionCtes(completionCtes_);
  std::vector<BasicClickHouseScalar<std::string>> scalars;
  if ((syntaxDialectTraits(context_.dialect).isTrino && at("WITH") && at("FUNCTION", 1)) || (!nested && (at("SELECT") || at("WITH")) && (context_.options.extension == SqlExtension::ClickHouse || lexerDialectTraits(context_.dialect).isSparkSql || isLakehouseSql(context_.dialect) || context_.options.extension == SqlExtension::RisingWave || context_.options.extension == SqlExtension::DuckDb || context_.options.extension == SqlExtension::Cloudberry || context_.options.extension == SqlExtension::Greenplum || context_.options.extension == SqlExtension::TimescaleDb || dialectTypeTraits(context_.dialect).hasTeradataKeywordArgs || syntaxDialectTraits(context_.dialect).isOracle || lexerDialectTraits(context_.dialect).isTiDb || syntaxDialectTraits(context_.dialect).isPostgres || syntaxDialectTraits(context_.dialect).isSqlServer || syntaxDialectTraits(context_.dialect).isNativeMySql || syntaxDialectTraits(context_.dialect).isH2 || dialectParserTraits(context_.dialect).hasSnowflakeParserRules || context_.options.extension == SqlExtension::BigQuery || (dialectParserTraits(context_.dialect).supportsPriorConnectByPrefix && !syntaxDialectTraits(context_.dialect).isOracle)))) { if (auto native = dialectStatement()) return std::move(*native); } auto ctes = withClause(recursive, std::string::npos, &scalars);
  if (!scalars.empty() && !queryAhead())
    fail("scalar WITH items require a query", DiagnosticCode::UnsupportedSyntax);
  // Return directly into one result slot. Assigning every branch to a
  // local reserves a separate Statement temporary per branch in debug
  // builds, even while withClause recursively parses a nested CTE.
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const auto parseBody = [&]() -> ModelStatement {
    if (queryAhead()) {
      if (!ctes.empty() && syn.isNativeMySql)
        return select(nested, false, false, false, completionCtes.size,
                      SelectWith{begin, std::exchange(recursive, false), std::exchange(ctes, {})});
      return select(nested);
    }
    if (!ctes.empty() && !dmlGrammar().leadingWith) {
      if (syn.isH2)
        fail("H2 accepts WITH before a query, including a source query after the write target");
      fail("this dialect does not accept a leading WITH on DML",
           DiagnosticCode::UnsupportedSyntax);
    }
    if (auto native = dialectStatement()) {
      if ((!ctes.empty() && !((context_.options.extension == SqlExtension::DatabricksSql || context_.options.extension == SqlExtension::Hive) && native->kind == StatementKind::DialectDml)) || (nested && native->kind != StatementKind::DialectDataTransfer)) fail("this dialect command requires a standalone statement");
      return std::move(*native);
    } else if (syn.isCorePostgres &&
        (at("CREATE") || at("ALTER") || at("DROP")) && at("EXTENSION", 1)) {
      if (!ctes.empty() || nested) fail("PostgreSQL extension changes require a standalone statement");
      return postgresExtensionStatement();
    } else if (sessionStatementAhead()) {
      if (!ctes.empty() || nested) fail("session settings require a standalone statement");
      return sessionStatement();
    } else if (privilegeStatementAhead()) {
      if (!ctes.empty() || nested) fail("privilege changes require a standalone statement");
      return privilegeStatement();
    } else if (mySqlReplicationAhead()) {
      if (!ctes.empty() || nested) fail("MySQL replication controls require a standalone statement");
      return mySqlReplicationStatement();
    } else if (transactionAhead()) {
      if (!ctes.empty()) fail("WITH cannot precede a transaction statement");
      return transactionStatement();
    } else if (at("DO") &&
               hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::MySqlDo)) {
      if (!ctes.empty() || nested) fail("DO requires a standalone statement");
      expect("DO");
      CstSpanGuard doGuard(*this, cst::SyntaxKind::MySqlDoStatement, previous().range.begin);
      ModelStatement s;
      s.kind = StatementKind::MySqlDo;
      if (syn.isExactMySql) {
        // MySQL's DO uses the select item list, including aliases.
        projections(s.projections, true);
      } else {
        do {
          const auto value = expression();
          requireScalar(value);
          s.projections.push_back({value, {}});
        } while (eat(","));
      }
      if (!at(";") && current().kind != TokenKind::End)
        fail("DO accepts an expression list without query clauses");
      return s;
    } else if (dmlGrammar().mysql && (at("PREPARE") || at("EXECUTE") || at("DEALLOCATE") ||
                                     (at("DROP") && at("PREPARE", 1)))) {
      if (!ctes.empty()) fail("WITH cannot precede a prepared statement control");
      return preparedStatement();
    } else if (dialectPreparedAhead()) {
      if (!ctes.empty()) fail("WITH cannot precede a prepared statement control");
      return dialectPrepared();
    } else if ((syn.isCorePostgres || context_.options.extension == SqlExtension::OpenGauss) && (at("PREPARE") || at("EXECUTE") || at("DEALLOCATE"))) {
      if (!ctes.empty()) fail("WITH cannot precede a prepared statement control");
      return postgresPrepared();
    } else if (syn.isCorePostgres && (at("DECLARE") || at("FETCH") || at("MOVE") || at("CLOSE"))) {
      if (!ctes.empty()) fail("WITH cannot precede cursor control");
      return postgresCursor();
    } else if (sqlServerTableDeclarationAhead()) {
      if (!ctes.empty()) fail("WITH cannot precede a table variable declaration");
      return sqlServerTableDeclaration();
    } else if (sqlServerCursorAhead()) {
      if (!ctes.empty()) fail("WITH cannot precede a cursor statement");
      return sqlServerCursor();
    } else if (sqlServerScalarStatementAhead()) {
      if (!ctes.empty() || nested) fail("local scalar variables require a standalone SQL Server statement");
      return sqlServerScalarStatement();
    } else if (postgresEventTriggerAhead()) {
      if (!ctes.empty() || nested) fail("PostgreSQL event trigger commands require a standalone statement");
      return postgresEventTriggerStatement();
    } else if (postgresForeignDataAhead()) {
      if (!ctes.empty() || nested) fail("PostgreSQL foreign-data commands require a standalone statement");
      return postgresForeignDataStatement();
    } else if (postgresRoleAhead()) {
      if (!ctes.empty() || nested) fail("PostgreSQL role changes require a standalone statement");
      return postgresRoleStatement();
    } else if (oracleSynonymAhead()) {
      if (!ctes.empty() || nested) fail("Oracle synonym changes require a standalone statement");
      return oracleSynonymStatement();
    } else if (oracleDatabaseLinkAhead()) {
      if (!ctes.empty() || nested) fail("Oracle database links require a standalone statement");
      return oracleDatabaseLinkStatement();
    } else if (oracleStorageAhead()) {
      if (!ctes.empty() || nested) fail("Oracle storage changes require a standalone statement");
      return oracleStorageStatement();
    } else if (mySqlAccountAhead()) {
      if (!ctes.empty() || nested) fail("MySQL account changes require a standalone statement");
      return mySqlAccountStatement();
    } else if (syn.isSqlServer && at("UPDATE") && at("STATISTICS", 1)) {
      if (!ctes.empty()) fail("WITH cannot precede UPDATE STATISTICS");
      return sqlServerUpdateStatistics();
    } else if (syn.isSqlServer && at("STATISTICS", 1) &&
               (at("CREATE") || at("DROP"))) {
      if (!ctes.empty()) fail("WITH cannot precede statistics DDL");
      return at("CREATE") ? sqlServerCreateStatistics() : sqlServerDropStatistics();
    } else if (syn.isCorePostgres &&
               (at("CREATE") || at("ALTER") || at("DROP")) && (at("PUBLICATION", 1) || at("SUBSCRIPTION", 1))) {
      if (!ctes.empty() || nested) fail("PostgreSQL replication commands require a standalone statement");
      return at("PUBLICATION", 1) ? postgresPublicationStatement() : postgresSubscriptionStatement();
    } else if (syn.isCorePostgres &&
               (at("CREATE") || at("ALTER") || at("DROP")) && at("STATISTICS", 1)) {
      if (!ctes.empty()) fail("WITH cannot precede PostgreSQL statistics commands");
      return postgresStatisticsStatement();
    } else if (syn.isExactMySql && at("SET") &&
               (at("ROLE", 1) || (at("DEFAULT", 1) && at("ROLE", 2)))) {
      if (!ctes.empty()) fail("WITH cannot precede a role statement");
      return roleStatement();
    } else if (syn.isMySqlOrMariaDb && (at("SIGNAL") || at("RESIGNAL"))) {
      if (!ctes.empty() || nested) fail("MySQL SIGNAL requires a standalone statement or a stored program");
      return mysqlSignalStatement();
    } else if (dmlGrammar().mysql && mysqlSetVariablesAhead()) {
      if (!ctes.empty() || nested) fail("MySQL variable assignment requires a standalone statement");
      return mysqlSetVariables();
    } else if (syn.isExactMySql && at("LOAD") && at("DATA", 1)) {
      if (!ctes.empty() || nested) fail("LOAD DATA requires a standalone MySQL statement");
      return mysqlLoadStatement();
    } else if (syn.isOracle && at("ALTER") && at("SESSION", 1)) {
      if (!ctes.empty() || nested) fail("ALTER SESSION is a standalone Oracle statement");
      return oracleSessionStatement();
    } else if (at("PRAGMA")) {
      if (!ctes.empty()) fail("WITH cannot precede a PRAGMA statement");
      return pragmaStatement();
    } else if (syn.isSqlite && (at("VACUUM") || at("ANALYZE") || at("REINDEX"))) {
      if (!ctes.empty()) fail("WITH cannot precede a SQLite maintenance statement");
      return sqliteMaintenanceStatement();
    } else if (at("REFRESH") &&
               (syn.isCorePostgres || context_.options.extension == SqlExtension::Dameng ||
                hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::TrinoMaterializedViews))) {
      if (!ctes.empty() || nested) fail("REFRESH MATERIALIZED VIEW requires a standalone statement");
      return refreshMaterializedView();
    } else if ((syn.isCorePostgres || context_.options.extension == SqlExtension::OpenGauss) &&
               (at("REPACK") || at("REINDEX") || at("WAIT") ||
                (context_.options.extension == SqlExtension::None && at("CLUSTER")))) {
      if (!ctes.empty() || nested) fail("PostgreSQL maintenance commands require a standalone statement");
      return postgresMaintenanceStatement();
    } else if (syn.isNativePostgres &&
               at("CHECKPOINT")) {
      if (!ctes.empty() || nested) fail("CHECKPOINT requires a standalone statement");
      take();
      if (!at(";") && current().kind != TokenKind::End)
        fail("CHECKPOINT does not accept arguments");
      ModelStatement s;
      s.kind = StatementKind::PostgresCheckpoint;
      return s;
    } else if (at("VACUUM") || (syn.isNativePostgres && (at("ANALYZE") || at("ANALYSE")))) {
      if (!ctes.empty() || nested) fail("VACUUM and ANALYZE require standalone statements");
      return vacuumStatement();
    } else if ((at("LOCK") || at("UNLOCK")) && !at("INSTANCE", 1) &&
               syn.isCoreMySqlOrMariaDb) {
      if (!ctes.empty()) fail("WITH cannot precede a session table lock statement");
      return mysqlSessionLocks();
    } else if (at("HANDLER") && syn.isCoreMySqlOrMariaDb) {
      if (!ctes.empty() || nested) fail("HANDLER is a standalone session command");
      return mysqlHandler();
    } else if (at("LOCK") && (syn.isOracle || syn.isDb2 || syn.isCorePostgres)) {
      if (!ctes.empty()) fail("WITH cannot precede a table lock statement");
      return tableLockStatement();
    } else if (at("COPY")) {
      if (!ctes.empty()) fail("WITH cannot precede a COPY statement");
      return copyStatement();
    } else if (dialectExplainAhead()) {
      if (!ctes.empty() || nested) fail("EXPLAIN requires a standalone statement");
      return dialectExplain();
    } else if (syn.isH2 && at("EXPLAIN")) {
      if (!ctes.empty() || nested) fail("EXPLAIN is a standalone H2 statement");
      return h2Explain();
    } else if ((syn.isCorePostgres || context_.options.extension == SqlExtension::OpenGauss) && at("EXPLAIN")) {
      if (!ctes.empty()) fail("WITH cannot precede EXPLAIN");
      return postgresExplain();
    } else if (mysqlExplainAhead()) {
      if (!ctes.empty() || nested) fail("EXPLAIN is a standalone MySQL statement");
      return mysqlExplain();
    } else if (tiDbExplainAhead()) {
      if (!ctes.empty() || nested) fail("EXPLAIN is a standalone TiDB statement");
      return tiDbExplain();
    } else if (syn.isTiDb && at("RECOMMEND")) {
      if (!ctes.empty() || nested) fail("RECOMMEND INDEX is a standalone TiDB statement");
      return tiDbIndexAdvisor();
    } else if (syn.isTiDb && (at("RECOVER") || at("FLASHBACK"))) {
      if (!ctes.empty() || nested) fail("TiDB recovery is a standalone statement");
      return tiDbRecovery();
    } else if (at("SHOW") || at("DESCRIBE") || at("DESC") ||
               (dmlGrammar().mysql && at("EXPLAIN")) ||
               (syn.isTiDb && at("ADMIN"))) {
      if (!ctes.empty()) fail("WITH cannot precede an inspection statement");
      return inspectionStatement();
    } else if (syn.isSqlServer && (at("EXEC") || at("EXECUTE"))) {
      if (!ctes.empty()) fail("WITH cannot precede an EXECUTE statement");
      return sqlServerExecuteStatement();
    } else if (syn.isH2 && at("CALL") &&
               at("(", 2) && (at("TABLE", 1) || at("TABLE_DISTINCT", 1))) {
      return h2CallTable();
    } else if (callAhead()) {
      if (context_.options.extension == SqlExtension::Dameng && (nested || !ctes.empty()))
        fail("a Dameng module invocation requires a standalone statement");
      if (syn.isFirebird && !ctes.empty())
        fail("Firebird EXECUTE PROCEDURE is a standalone statement");
      return callStatement();
    } else if (at("MERGE")) {
      if (syn.isDerby && !ctes.empty())
        fail("Derby MERGE does not accept a leading WITH clause");
      return syn.isH2 && !h2MergeUsingAhead() ? h2MergeInto() : merge();
    } else if (at("INSERT"))
      return insert();
    else if (nativeUpsertMode())
      return insert(InsertVerb::NativeUpsert);
    else if (at("UPSERT")) {
      if (!dmlGrammar().cockroachUpsert)
        fail("UPSERT is unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
      return insert(InsertVerb::CockroachUpsert);
    } else if ((dmlGrammar().mysql || syn.isSqlite) && at("REPLACE"))
      return insert(InsertVerb::Replace);
    else if (at("UPDATE"))
      return update();
    else if (at("DELETE"))
      return deleteStatement();
    else if (syn.isPostgres &&
             usesCoreSqlGrammar(context_.options.extension) && at("POLICY", 1) &&
             (at("CREATE") || at("ALTER") || at("DROP"))) {
      if (!ctes.empty()) fail("WITH cannot precede a row policy statement");
      return rowPolicyStatement();
    } else if (at("CREATE") || at("ALTER") || at("DROP") || at("TRUNCATE") ||
             at("RENAME") || at("COMMENT")) {
      if (!ctes.empty())
        fail("WITH is not accepted before this DDL statement");
      return ddl();
    } else {
      // Recognized statement families outside this frontend stay informational
      // in the editor. An arbitrary word/typo is a syntax error, not a promise
      // of a future grammar extension.
      static const std::unordered_set<std::string> otherStatements = {
          "SHOW",     "DESCRIBE",  "DESC",       "EXPLAIN",  "USE",
          "SET",      "CALL",      "BEGIN",      "START",    "COMMIT",
          "ROLLBACK", "SAVEPOINT", "RELEASE",    "END",      "ABORT",
          "DO",       "MERGE",     "GRANT",      "REVOKE",   "ANALYZE",
          "VACUUM",   "REINDEX",   "CLUSTER",    "COPY",     "IMPORT",
          "EXPORT",   "LOAD",      "UNLOAD",     "LOCK",     "UNLOCK",
          "AUDIT",    "NOAUDIT",   "FLASHBACK",  "PURGE",    "PREPARE",
          "EXECUTE",  "EXEC",      "DEALLOCATE", "DISCARD",  "LISTEN",
          "NOTIFY",   "UNLISTEN",  "DECLARE",    "FETCH",    "CLOSE",
          "MOVE",     "OPEN",      "RESET",      "REASSIGN", "REFRESH",
          "REPAIR",   "OPTIMIZE",  "CHECK",      "CHECKSUM", "FLUSH",
          "KILL",     "INSTALL",   "UNINSTALL",  "BACKUP",   "RESTORE",
          "DBCC",     "PRINT",     "RAISERROR",  "THROW",    "WAITFOR",
          "DENY",     "ENABLE",    "DISABLE",    "SHUTDOWN", "HELP",
          "HANDLER",  "DELIMITER", "SIGNAL",     "RESIGNAL", "GET",
          "IF",       "WHILE",     "LOOP",       "REPEAT",   "RETURN",
          "VALUES",   "TABLE",     "CHECKPOINT", "SECURITY", "BULK",
          "REPLACE",  "GO"};
      if (current().kind == TokenKind::Word &&
          otherStatements.count(asciiUpper(current().value)))
        fail("statement family is not supported by the local parser: " +
                 current().value,
             DiagnosticCode::UnsupportedSyntax);
      fail("unrecognized SQL statement start: " + current().value);
    }
  };
  auto s = parseBody();
  if (!ctes.empty() && s.ext().vitessSequence)
    fail("Vitess SELECT NEXT cannot follow WITH");
  if (!ctes.empty() && s.kind == StatementKind::Insert && dmlGrammar().mysql)
    fail("MySQL INSERT places WITH before its source SELECT",
         DiagnosticCode::UnsupportedSyntax);
  if (!ctes.empty() && dmlGrammar().openGaussDuplicateKey &&
      std::any_of(s.conflicts.begin(), s.conflicts.end(),
                  [](const auto &arm) { return isDuplicateKeyAction(arm.action); })) {
    context_.report(DiagnosticCode::InvalidQueryShape, s.conflicts.front().origin,
                    "openGauss ON DUPLICATE KEY UPDATE cannot be combined with WITH");
    throw ParseFailure{};
  }
  if (s.kind == StatementKind::Insert || s.kind == StatementKind::Update ||
      s.kind == StatementKind::Delete) {
    if (syn.isOracle) oracleErrorLogging(s);
    writeStatementTail(s);
    if (!nested) sqlServerQueryHints(s);
  }
  if (recursive && s.kind == StatementKind::Merge && syn.isPostgres)
    fail("PostgreSQL MERGE does not allow WITH RECURSIVE", DiagnosticCode::InvalidQueryShape);
  if (!ctes.empty() || !scalars.empty()) {
    if (!s.ctes.empty() || !s.ext().clickHouseScalars.empty())
      fail("nested WITH scopes require a separate wrapper",
           DiagnosticCode::UnsupportedSyntax);
    s.ctes = std::move(ctes);
    s.mutExt().clickHouseScalars = std::move(scalars);
    s.recursiveWith = recursive;
  }
  s.origin = {begin, previous().range.end};
  if (!statementRecovered_) validateDialectStatement(s);
  endStatement(nested);
  finishDialectStatement(s);
  return s;
}
ModelStatement Parser::defaultDialectPrepared() {
  fail("prepared statement control is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
}
ModelStatement Parser::defaultSessionStatement() {
  fail("this dialect does not support the requested session setting", DiagnosticCode::UnsupportedSyntax);
}
RoleAccount Parser::mySqlRoleAccount(bool allowCurrentUser) {
  RoleAccount account;
  account.range.begin = current().range.begin;
  const auto part = [&] {
    if (at("CURRENT_USER") || (!nameToken() && current().kind != TokenKind::String))
      fail("expected a MySQL account name or a quoted account part");
    auto token = take();
    return token.value;
  };
  if (allowCurrentUser && eat("CURRENT_USER")) {
    account.currentUser = true;
    if (eat("(")) expect(")");
  } else {
    account.name = part();
    if (eat("@")) account.host = part();
  }
  account.range.end = previous().range.end;
  return account;
}
ModelStatement Parser::roleStatement() {
  ModelStatement result;
  result.kind = StatementKind::Role;
  auto &command = result.role.emplace();
  expect("SET");
  CstSpanGuard roleGuard(*this, cst::SyntaxKind::RoleStatement, previous().range.begin);
  const bool accountDefault = eat("DEFAULT");
  if (accountDefault) command.scope = RoleScope::AccountDefault;
  expect("ROLE");
  const auto accounts = [&](std::vector<RoleAccount> &list) {
    do list.push_back(mySqlRoleAccount()); while (eat(","));
  };
  if (!accountDefault && eat("DEFAULT")) {
    command.mode = RoleMode::Default;
  } else if (eat("NONE")) {
    command.mode = RoleMode::None;
  } else if (eat("ALL")) {
    command.mode = RoleMode::All;
    if (!accountDefault && eat("EXCEPT")) {
      command.mode = RoleMode::AllExcept;
      accounts(command.roles);
    }
  } else {
    accounts(command.roles);
  }
  if (accountDefault) {
    expect("TO");
    accounts(command.recipients);
  }
  return result;
}
ModelStatement Parser::defaultCallStatement() {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (syn.isTiDb) fail("TiDB does not support stored procedure CALL", DiagnosticCode::UnsupportedSyntax);
  if (syn.isSqlite || syn.isSqlServer)
    fail("CALL is not available in this dialect baseline",
         DiagnosticCode::UnsupportedSyntax);
  ModelStatement s;
  s.kind = StatementKind::Call;
  expect("CALL");
  CstSpanGuard callGuard(*this, cst::SyntaxKind::CallStatement, previous().range.begin);
  const auto routineName = referencedName(NameCompletionKind::Procedure); s.routine = canon(routineName);
  if (syn.isNativeOracle && at("@")) {
    s.mutExt().oracleRoutineLink = oracleRemoteInvocation(routineName, s.arguments, true);
    return s;
  }
  if (!(syn.isMySqlOrMariaDb || syn.isDb2) || at("(")) {
    expect("(");
    if (!eat(")")) {
      std::unordered_set<std::string> namedArguments;
      do { s.arguments.push_back(callArgument(routineName, s.arguments.size(), namedArguments, true)); } while (eat(","));
      expect(")");
    }
  }
  return s;
}
QueryId Parser::storeQuery(ModelStatement &&s) {
  if (syntaxNodes_ + astExprCount() + astQueryCount() >=
          context_.options.limits.nodes ||
      astQueryCount() >= context_.options.limits.queries)
    fail("AST query limit exceeded", DiagnosticCode::ResourceLimit);
  return astAddQuery(std::move(s));
}
void Parser::projections(std::vector<ModelProjection> &out, bool selectList, bool nested) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool oracleReturning = !selectList && syn.isNativeOracle;
  CstSpanGuard listGuard(*this, cst::SyntaxKind::SelectItemList, current().range.begin);
  do {
    const auto projectionBegin = current().range.begin;
    if (selectList) {
      if (auto err = recoverMissingExpression(projectionBegin, /*stopAtComma=*/true, /*stopAtCloseParen=*/nested)) {
        out.push_back({*err, {}});
        if (!at(",")) break;
        continue;
      }
    }
    try {
    CstSpanGuard itemGuard(*this, cst::SyntaxKind::SelectItem, projectionBegin);
    std::optional<NamePart> assignedAlias;
    auto scalarAssignment = selectList && sqlServerLocalVariableAhead() && sqlServerScalarOperatorAhead(1)
        ? sqlServerScalarAssignment() : nullptr;
    const bool prefixAlias = selectList && context_.options.extension == SqlExtension::DuckDb &&
                             nameToken() && at(":", 1);
    if (prefixAlias) {
      assignedAlias = declaredAlias();
      expect(":");
    }
    if (!scalarAssignment && selectList && syn.isSqlServer && at("=",1)) {
      if (current().kind==TokenKind::String) {
        const auto token=take();
        if (token.value.empty()) fail("empty projection aliases cannot be represented by this output model",DiagnosticCode::UnsupportedSyntax);
        assignedAlias=NamePart{token.value,true,token.range};
      } else if (nameToken()) assignedAlias=namePart();
      if (assignedAlias) {
        if (assignedAlias->text.empty())
          fail("empty projection aliases cannot be represented by this output model",DiagnosticCode::UnsupportedSyntax);
        expect("=");
      }
    }
    ExprId e;
    {
      struct RestoreDepth {
        std::size_t &target;
        std::size_t saved;
        ~RestoreDepth() {target=saved;}
      } restore{projectionExpressionDepth_,projectionExpressionDepth_};
      projectionExpressionDepth_=depth_+1;
      e = expression();
    }
    if (prefixAlias && (at("AS") || alias(false)))
      fail("a DuckDB projection cannot declare both prefix and trailing aliases");
    if (!prefixAlias && assignedAlias && (at("AS") || nameToken() || current().kind==TokenKind::String))
      fail("a T-SQL projection cannot declare both assignment and trailing aliases");
    ModelProjection projection;
    projection.expression = e;
    if (scalarAssignment) { requireScalar(e); projection.sqlServerAssignment = std::make_shared<ModelSqlServerScalarAssignment>(ModelSqlServerScalarAssignment{*scalarAssignment, 0}); }
    if (selectList && customWildcardProjection(projection, projectionBegin)) {
      out.push_back(std::move(projection));
      continue;
    }
    const auto extension = context_.options.extension;
    const bool star = astExpr(e).kind == ExprKind::Star;
    const bool starRocks = extension == SqlExtension::StarRocks;
    const bool doris = isDorisGrammar(extension);
    const bool duckDb = extension == SqlExtension::DuckDb;
    if (selectList && star && duckDb) duckDbWildcardModifiers(projection);
    while (selectList && star && !duckDb) {
      const bool exclude = (starRocks || extension == SqlExtension::Redshift) && at("EXCLUDE");
      const bool except = (extension == SqlExtension::ClickHouse || starRocks || doris || dialectParserTraits(context_.dialect).hasH2ParserRules || lexerDialectTraits(context_.dialect).isSparkSql || dialectParserTraits(context_.dialect).hasGoogleSqlParserRules) && at("EXCEPT") &&
          !at("ALL", 1) && !at("DISTINCT", 1) && !queryAhead(1);
      if (exclude || except) {
        if (projection.exclusionKeyword.end) fail("wildcard exclusion may appear only once");
        projection.exclusionKeyword = take().range;
        const bool list = at("(") || starRocks || doris;
        if (list) expect("(");
        do {
          syntaxNode();
          auto column = (doris || dialectParserTraits(context_.dialect).hasH2ParserRules) ? qualifiedName() : QualifiedName{namePart()};
          if (at(".") && !dialectParserTraits(context_.dialect).hasH2ParserRules)
            fail("qualified wildcard exclusions are not yet supported", DiagnosticCode::UnsupportedSyntax);
          std::vector<std::string> colParts; for (const auto &p : column) colParts.push_back(canonicalIdentifier(context_.dialect, p.text, p.quoted)); projection.excludedColumns.push_back({std::move(colParts), {column.front().range.begin, column.back().range.end}});
        } while (list && eat(","));
        if (list) expect(")"); if (cstRecorder_ && previous().range.end > projection.exclusionKeyword.begin) cstRecorder_->recordSpan(cst::SyntaxKind::WildcardModifierClause, {projection.exclusionKeyword.begin, previous().range.end});
      } else if ((doris || dialectParserTraits(context_.dialect).hasGoogleSqlParserRules || extension == SqlExtension::DatabricksSql) && at("REPLACE")) {
        if (projection.replacementKeyword.end) fail("wildcard REPLACE may appear only once");
        projection.replacementKeyword = take().range;
        expect("(");
        do {
          syntaxNode();
          const auto value = expression();
          requireScalar(value);
          const auto target = alias(false);
          if (!target) fail("a wildcard replacement expression requires its target column alias");
          projection.replacements.push_back({value, duckDb ? target->text : canonicalIdentifier(context_.dialect, target->text, target->quoted), target->range});
        } while (eat(","));
        expect(")"); if (cstRecorder_ && previous().range.end > projection.replacementKeyword.begin) cstRecorder_->recordSpan(cst::SyntaxKind::WildcardModifierClause, {projection.replacementKeyword.begin, previous().range.end});
      } else {
        break;
      }
      if (!doris && !dialectParserTraits(context_.dialect).hasGoogleSqlParserRules && extension != SqlExtension::DatabricksSql) break;
    }
    if (duckDb && at("AS") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String) {
      take();
      const auto literal = take();
      projection.alias = canonicalIdentifier(context_.dialect, literal.value, true); projection.aliasOrigin = literal.range; projection.aliasQuoted = true;
    } else {
      if (selectList && context_.names.oracleBulkSelect && completionNameAhead() &&
          current().range.begin == nameCompletionProbe_->offset && astExpr(e).origin.end < current().range.begin)
        nameCompletionProbe_->expressionKeywords.emplace_back("BULK COLLECT INTO");
      if (!oracleReturning && !oracleBulkSelectAhead()) {
        // Only a projection alias declares a new label here. Wildcard
        // REPLACE (... AS column) above refers to an existing column.
        if (!assignedAlias && nameCompletionProbe_ && at("AS") && cursor_ + 1 < tokens_.size() &&
            tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset)
          nameCompletionProbe_->kind = NameCompletionKind::AliasDeclaration;
        const bool hasAs = !assignedAlias && at("AS"); const auto ab = hasAs ? current().range.begin : 0; const auto aPart = assignedAlias ? assignedAlias : alias(false); if (aPart) { projection.alias = duckDb ? aPart->text : canonicalIdentifier(context_.dialect, aPart->text, aPart->quoted); projection.aliasOrigin = aPart->range; projection.aliasQuoted = aPart->quoted; } if (cstRecorder_ && aPart && !assignedAlias && aPart->range.end > (hasAs ? ab : aPart->range.begin)) cstRecorder_->recordSpan(cst::SyntaxKind::AliasClause, {hasAs ? ab : aPart->range.begin, aPart->range.end});
        if (nameCompletionProbe_ && !assignedAlias && !star && aPart &&
            aPart->range.begin == nameCompletionProbe_->offset &&
            nameCompletionProbe_->kind != NameCompletionKind::AliasDeclaration)
          nameCompletionProbe_->implicitAlias = true;
      }
    }
    const bool hasProjAlias = !projection.alias.empty() || projection.aliasOrigin.end > projection.aliasOrigin.begin;
    if (hasProjAlias && star) fail("wildcard cannot have an alias");
    if (projection.sqlServerAssignment && (hasProjAlias || star))
      fail("a SQL Server SELECT assignment requires a scalar value without a projection alias");
    if (!out.empty() && bool(projection.sqlServerAssignment) != bool(out.front().sqlServerAssignment))
      fail("SQL Server SELECT variable assignments cannot be combined with a result projection");
    out.push_back(std::move(projection));
    } catch (const ParseFailure &) {
      if (!selectList || !recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
      out.push_back({makeErrorExpr({projectionBegin, current().range.begin}), {}});
      syncToClauseBoundary(/*stopAtComma=*/true, /*stopAtCloseParen=*/nested);
      if (!at(",")) break;
    }
  } while (eat(",") && !(selectList && dialectParserTraits(DialectProfile{context_.dialect, context_.options.extension}).supportsTrailingComma && (at("FROM") || at("WHERE") || at("GROUP") || at("HAVING") || at("WINDOW") || at("QUALIFY") || at("ORDER") || at("LIMIT") || at("UNION") || at("INTERSECT") || at("EXCEPT") || at(";") || at(")") || current().kind == TokenKind::End))); if (selectList && context_.options.extension == SqlExtension::Redshift && eat("EXCLUDE")) { const bool lp = eat("("); do { (void)qualifiedName(); } while (eat(",") && !at(")")); if (lp) expect(")"); }
}
bool Parser::oracleBulkSelectAhead() const {
  return (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativeOracle || context_.options.extension == SqlExtension::Dameng) &&
      context_.names.oracleBulkSelect && at("BULK") &&
      (at("COLLECT", 1) ||
       (nameCompletionProbe_ && tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).range.begin ==
                                    nameCompletionProbe_->offset));
}
void Parser::oracleOutputTargets(std::vector<ExprId> &targets, bool collect) {
  if (collect) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"COLLECT INTO"};
    expect("COLLECT");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"INTO"};
  }
  expect("INTO");
  do {
    if (targets.size() >= context_.options.limits.columnsPerQuery)
      fail("PL/SQL output target count exceeds the column limit", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) nameCompletionProbe_->oracleOutputDestination = collect;
    targets.push_back(expression());
  } while (eat(","));
}
ExprId Parser::assignmentValue() {
  if (at("DEFAULT") && !at("(", 1)) {
    if (!dmlGrammar().defaultExpression)
      fail("DEFAULT expressions are not available in this dialect",
           DiagnosticCode::UnsupportedSyntax);
    take();
    return (cstRecorder_ ? cstRecorder_->recordSpan(cst::SyntaxKind::DefaultExpr, previous().range) : void()), node(ExprKind::Default, previous().range, "", {}, {});
  }
  auto value = expression();
  requireScalar(value);
  return value;
}
void Parser::assignments(std::vector<Assignment> &out, bool qualified, const ModelTable *target,
                         bool updateSet) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  do {
    const auto assignBegin = current().range.begin;
    Assignment assignment;
    try {
    if (sqlServerLocalVariableAhead()) {
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->sqlServerWriteVariable = true;
      const auto output = sqlServerScalarAssignment();
      assignment.sqlServerVariable = node(ExprKind::Parameter, output->variable.origin, output->variable.name, {}, {});
      assignment.sqlServerOperation = output->operation;
      auto offset = std::size_t{1};
      while (at(".", offset) && offset < 7) offset += 2;
      const bool capture = nameToken() && sqlServerScalarOperatorAhead(offset).has_value();
      if (!capture) {
        assignment.value = expression();
        requireScalar(assignment.value);
        out.push_back(std::move(assignment));
        if (cstRecorder_ && previous().range.end > assignBegin) cstRecorder_->recordSpan(cst::SyntaxKind::Assignment, {assignBegin, previous().range.end});
        continue;
      }
      if (!updateSet || !dmlGrammar().output || output->operation != SqlServerScalarOperator::Assign)
        fail("assigning a column value to a variable requires UPDATE SET @variable = column operator expression");
    }
    if (sqlServerXmlModifyAhead()) {
      if (assignment.sqlServerVariable)
        fail("XML modify cannot be combined with SQL Server variable assignment");
      if (target) noteTableColumn(*target);
      const auto column = namePart();
      assignment.targets.push_back(node(ExprKind::Name, column.range, {}, {column}, {}));
      assignment.sqlServerOperation = SqlServerScalarOperator::XmlModify;
      assignment.value = sqlServerXmlModifyArgument(column.range);
      out.push_back(std::move(assignment));
      if (cstRecorder_ && previous().range.end > assignBegin) cstRecorder_->recordSpan(cst::SyntaxKind::Assignment, {assignBegin, previous().range.end});
      continue;
    }
    const bool tuple = eat("(");
    do {
      const auto begin = current().range.begin;
      if (target && !target->oracleDatabaseLink) noteTableColumn(*target);
      auto name = qualifiedName();
      if (nameCompletionProbe_ && !tuple && syn.isNativeOracle &&
          nameCompletionProbe_->kind == NameCompletionKind::TableColumn &&
          name.back().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->oracleAssignmentTarget = true;
      if (nameCompletionProbe_ && updateSet && !tuple && !assignment.sqlServerVariable &&
          nameCompletionProbe_->kind == NameCompletionKind::None &&
          name.back().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->kind = NameCompletionKind::UpdateAssignmentTarget;
      if (!qualified && name.size() != 1)
        fail("assignment target must be an unqualified column");
      const auto base=node(ExprKind::Name,{begin,previous().range.end},{},std::move(name),{});
      auto target=base;
      if (syn.isPostgres && at("[")) {
        target=postfix(target);
        const auto &subscript=astExpr(target);
        if (subscript.kind!=ExprKind::Subscript || subscript.operands.front()!=base)
          fail("assignment target cannot contain a type cast");
      }
      assignment.targets.push_back(target);
    } while (tuple && eat(","));
    if (tuple)
      expect(")");
    const auto operation = syn.isSqlServer ? sqlServerScalarOperatorAhead(0) : std::nullopt;
    if (operation) {
      assignment.sqlServerOperation = *operation;
      take();
      if (*operation != SqlServerScalarOperator::Assign && at("DEFAULT"))
        fail("DEFAULT is unavailable for a compound SQL Server assignment");
    } else {
      if (!(syn.isSqlite && eat("=="))) expect("=");
    }
    if (tuple && at("(") && !at("SELECT", 1) && !at("WITH", 1)) {
      const auto begin = take().range.begin;
      std::vector<ExprId> values;
      do {
        values.push_back(assignmentValue());
      } while (eat(","));
      expect(")");
      if (values.size() != assignment.targets.size())
        fail("row assignment column/value counts differ");
      assignment.value = node(ExprKind::Row,
                               {begin, previous().range.end},
                               "",
                               {},
                               std::move(values));
    } else if (updateSet && recoverMissingExpression(current().range.begin, /*stopAtComma=*/true, /*stopAtCloseParen=*/true)) {
      assignment.value = makeErrorExpr({assignBegin, current().range.begin});
    } else
      assignment.value = assignmentValue();
    if (tuple &&
        astExpr(assignment.value).kind != ExprKind::Row &&
        astExpr(assignment.value).kind != ExprKind::Subquery)
      fail("row assignment requires a row or SELECT subquery");
    if (tuple && (dmlGrammar().mysql || dmlGrammar().output))
      fail("row assignment is not supported by this dialect",
           DiagnosticCode::UnsupportedSyntax);
    out.push_back(std::move(assignment));
    if (cstRecorder_ && previous().range.end > assignBegin) cstRecorder_->recordSpan(cst::SyntaxKind::Assignment, {assignBegin, previous().range.end});
    } catch (const ParseFailure &) {
      if (!updateSet || !recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
      assignment.value = makeErrorExpr({assignBegin, current().range.begin});
      out.push_back(std::move(assignment));
      syncDmlAssignmentBoundary();
      if (!at(",")) break;
    }
  } while (eat(",") && !(updateSet && recoveryEnabled_ && (at("FROM") || at("WHERE") || at("RETURNING") || at("OUTPUT") || at("ORDER") || at("LIMIT") || at(";") || current().kind == TokenKind::End) && (reportDiagnostic(DiagnosticCode::ExpectedToken, current().range, "expected identifier", "identifier"), cstRecorder_ ? cstRecorder_->recordMissing("identifier", current().range) : void(), statementRecovered_ = true, true)));
}
void Parser::defaultDmlTop(ModelStatement &s) {
  if (!dmlGrammar().output || !at("TOP"))
    return;
  expect("TOP");
  expect("(");
  s.limit = limitValue();
  expect(")");
  s.limitSyntax = LimitSyntax::Top;
}
void Parser::returning(ModelStatement &s) {
  const auto g = dmlGrammar();
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool mariaDb = syn.isMariaDb;
  const bool multiTable = (s.kind == StatementKind::Update && s.tables.size() > 1) ||
                          (s.kind == StatementKind::Delete && !s.deleteTargets.empty());
  const bool modernWrite = (s.kind != StatementKind::Update || context_.options.mariaDbAtLeast(13)) &&
                           (s.kind != StatementKind::Insert || context_.options.mariaDbAtLeast(10, 5));
  if (mariaDb && !multiTable && modernWrite && nameCompletionProbe_) {
    const auto offset = nameCompletionProbe_->offset;
    bool atContinuation = current().range.begin == offset;
    // A bare word after the target (or INSERT's source query) can parse as a
    // table/projection alias. Offer the clause while typing that partial word.
    if (!atContinuation && cursor_ >= 2 && previous().range.begin == offset &&
        asciiUpper(tokens_[cursor_ - 2].value) != "AS") {
      const auto aliasAtCursor = [offset](const std::string &alias, SourceRange origin) {
        return !alias.empty() && origin.begin == offset;
      };
      if (s.kind == StatementKind::Delete && s.target)
        atContinuation = aliasAtCursor(s.target->alias, s.target->aliasOrigin);
      if (s.insertSource == InsertSource::Query) {
        const auto &query = astQuery(s.source);
        atContinuation = (!query.tables.empty() && !query.tables.back().query &&
                          aliasAtCursor(query.tables.back().alias, query.tables.back().aliasOrigin)) ||
                         (!query.projections.empty() && query.projections.back().aliasOrigin.end > query.projections.back().aliasOrigin.begin && query.projections.back().aliasOrigin.begin == offset);
      }
    }
    if (atContinuation) nameCompletionProbe_->keywords.emplace_back("RETURNING");
  }
  const bool nativeOracle = syn.isNativeOracle;
  if (eat(g.output ? "OUTPUT" : "RETURNING") || (nativeOracle && eat("RETURN"))) {
    CstSpanGuard returningGuard(*this, cst::SyntaxKind::ReturningClause, previous().range.begin);
    if (g.returningNothing && at("NOTHING")) {
      s.mutExt().cockroachReturningNothing = SourceRange{previous().range.begin, take().range.end};
      return;
    }
    struct RestoreOutputScope {
      bool &merge;
      bool oldMerge;
      bool &postgres;
      bool oldPostgres;
      bool &oracle;
      bool oldOracle;
      ~RestoreOutputScope() { merge=oldMerge; postgres=oldPostgres; oracle=oldOracle; }
    } restore{mergeOutput_,mergeOutput_,postgresReturning_,postgresReturning_,oracleReturning_,oracleReturning_};
    postgresReturning_ = syn.isCorePostgres;
    mergeOutput_=(g.output || (postgresReturning_ && context_.options.postgresAtLeast(17))) && s.kind==StatementKind::Merge;
    const auto start=previous().range.begin;
    if (!g.output && !g.returning)
      fail("RETURNING is not available in this dialect",
           DiagnosticCode::UnsupportedSyntax);
    if (mariaDb) {
      const auto returningOrigin = previous().range;
      const auto versionError = [&](const char *message) {
        context_.report(DiagnosticCode::UnsupportedVersion, returningOrigin, message);
        throw ParseFailure{};
      };
      if (s.kind == StatementKind::Update && !context_.options.mariaDbAtLeast(13))
        versionError("UPDATE RETURNING requires MariaDB 13.0 or later");
      if (s.kind == StatementKind::Insert && !context_.options.mariaDbAtLeast(10, 5))
        versionError("INSERT or REPLACE RETURNING requires MariaDB 10.5 or later");
      if (multiTable) {
        context_.report(DiagnosticCode::ExpectedToken, returningOrigin,
                        "MariaDB RETURNING is available only for single-table UPDATE or DELETE");
        throw ParseFailure{};
      }
    }
    if (postgresReturning_ && !context_.options.postgresAtLeast(18) && at("WITH"))
      fail("RETURNING WITH requires PostgreSQL 18 or later", DiagnosticCode::UnsupportedVersion);
    if (postgresReturning_) {
      auto &output = s.mutExt().postgresReturning.emplace();
      output.origin.begin = start;
      if (eat("WITH")) {
        expect("(");
        do {
          syntaxNode();
          const auto aliasStart = current().range.begin;
          const bool old = eat("OLD");
          if (!old) expect("NEW");
          expect("AS");
          auto alias = namePart();
          output.aliases.push_back({old ? DmlRowVersion::Old : DmlRowVersion::New,
                                    canon(alias), {aliasStart, alias.range.end}});
        } while (eat(","));
        expect(")");
      }
    }
    oracleReturning_ = nativeOracle;
    projections(s.returning);
    oracleReturning_ = restore.oldOracle;
    if (mariaDb && at("INTO")) fail("MariaDB RETURNING does not accept INTO");
    if (s.ext().postgresReturning) s.mutExt().postgresReturning->origin.end = previous().range.end;
    if (syn.isFirebird && (s.kind == StatementKind::Update || s.ext().firebirdUpsert))
      s.mutExt().firebirdReturning = SourceRange{start, previous().range.end};
    if (g.output && eat("INTO")) {
      auto &sink=s.mutExt().outputInto.emplace();
      sink.origin.begin=start;
      sink.projections.swap(s.returning);
      sink.tableOrigin.begin=current().range.begin;
      if (sqlServerLocalVariableAhead()) {
        if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
          nameCompletionProbe_->sqlServerTableVariable = true;
          nameCompletionProbe_->kind = NameCompletionKind::Relation;
        }
        sink.tableVariable = take().value;
      } else {
        const auto sinkTable = referencedName(NameCompletionKind::Relation);
        if (sinkTable.size() > 3) fail("OUTPUT INTO requires a local table");
        sink.table = canon(sinkTable);
      }
      sink.tableOrigin.end=previous().range.end;
      if (at("(")) {
        std::vector<NamePart> sinkCols; columnList(sinkCols);
        for (const auto &c : sinkCols) { sink.columns.push_back(canon(c)); sink.columnOrigins.push_back(c.range); }
        if (nameCompletionProbe_ && std::any_of(sinkCols.begin(), sinkCols.end(), [&](const auto &c) { return c.range.begin == nameCompletionProbe_->offset; })) {
          auto &site = *nameCompletionProbe_;
          site.sqlServerOutputIntoColumn = true;
          site.sqlServerOutputIntoLocal = !sink.tableVariable.empty();
          site.columnTable = site.sqlServerOutputIntoLocal ? std::vector<std::string>{sink.tableVariable} : sink.table;
        }
      }
      sink.origin.end=previous().range.end; if (cstRecorder_ && sink.origin.end > sink.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::OutputIntoClause, sink.origin);
      if (eat("OUTPUT")) projections(s.returning);
    }
    if (g.returningInto) { CstSpanGuard intoGuard(*this, cst::SyntaxKind::IntoClause, current().range.begin);
      const bool plSql = nativeOracle && context_.names.oraclePlSql;
      if (plSql && completionNameAhead())
        nameCompletionProbe_->keywords = {"INTO", "BULK COLLECT INTO"};
      s.mutExt().oracleBulkReturning = plSql && eat("BULK");
      if (plSql) {
        oracleOutputTargets(s.returningInto, s.ext().oracleBulkReturning);
      } else {
        expect("INTO");
        do {
          if (s.returningInto.size() >= context_.options.limits.columnsPerQuery)
            fail("RETURNING INTO target count exceeds the column limit", DiagnosticCode::ResourceLimit);
          if (current().kind != TokenKind::Parameter) fail("RETURNING INTO requires bind variables");
          s.returningInto.push_back(primary());
        } while (eat(","));
        if (s.returningInto.size() != s.returning.size())
          fail("RETURNING/INTO counts differ");
      }
    }
  }
}
OrderItem Parser::orderItem() {
  OrderItem order; CstSpanGuard itemGuard(*this, cst::SyntaxKind::OrderItem, current().range.begin);
  order.expression = expression();
  requireScalar(order.expression);
  const bool clickHouse = context_.options.extension == SqlExtension::ClickHouse;
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (syn.isPostgres && eat("USING")) {
    if (eat("OPERATOR")) { expect("("); (void)qualifiedName(); expect(")"); }
    else if (current().kind == TokenKind::Symbol || current().kind == TokenKind::Word) take();
  } else if (syn.isCassandra && eat("ANN")) { expect("OF"); if (eat("[")) { if (!at("]")) { do { (void)expression(); } while (eat(",")); } expect("]"); } else (void)expression(); } else {
    order.descending = eat("DESC") || (clickHouse && eat("DESCENDING"));
    if (!order.descending) order.explicitAscending = eat("ASC") || (clickHouse && eat("ASCENDING"));
  }
  if (eat("NULLS")) { if (!nullOrdering() && !clickHouse) fail("NULLS FIRST/LAST is not available in this frontend", DiagnosticCode::UnsupportedSyntax); order.nulls = eat("FIRST") ? "FIRST" : (expect("LAST"), "LAST"); }
  return order;
}
void Parser::orderBy(ModelStatement &s) {
  if (eat("ORDER")) {
    const auto begin = previous().range.begin;
    const bool edb = context_.options.extension == SqlExtension::EdbAdvancedServer;
    const bool siblings = (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isOracle || edb) && eat("SIBLINGS");
    if (edb && s.hierarchy && s.hierarchy->orderSiblingsRange.end)
      fail("EDB hierarchy has already specified ORDER SIBLINGS BY");
    const bool clickHouse = context_.options.extension == SqlExtension::ClickHouse && s.kind == StatementKind::Select;
    if (!expectRecoverable("BY")) {
      syncToClauseBoundary(/*stopAtComma=*/false, /*stopAtCloseParen=*/false);
      return;
    }
    if ((context_.options.extension == SqlExtension::FabricWarehouse || context_.options.extension == SqlExtension::DuckDb || context_.options.extension == SqlExtension::ClickHouse || dialectParserTraits(context_.dialect).hasSparkSqlSignedLiterals || syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSqlServer) && s.kind == StatementKind::Select) {
      if (!syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSqlServer && completionNameAhead()) nameCompletionProbe_->expressionKeywords.push_back("ALL");
      if (eat("ALL")) {
        auto &all = s.mutExt().fabricWarehouseOrderAll.emplace();
        if (eat("ASC")) all.descending = false; else if (eat("DESC")) all.descending = true;
        if (eat("NULLS")) { if (!eat("FIRST")) expect("LAST"); }
        all.origin = {begin, previous().range.end};
        if (cstRecorder_ && all.origin.end > all.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::OrderByClause, all.origin);
        if (at(",")) fail("Fabric Warehouse ORDER BY ALL cannot include explicit sort keys");
        return;
      }
    }
    do {
      const auto itemBegin = current().range.begin;
      if (auto err = recoverMissingExpression(itemBegin, /*stopAtComma=*/true, /*stopAtCloseParen=*/true)) {
        OrderItem item;
        item.expression = *err;
        s.orderBy.push_back(std::move(item));
        if (!at(",")) break;
        continue;
      }
      try {
        if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isDb2 && s.kind == StatementKind::Select) {
          if (const auto inherited = db2OrderOf(false)) {
            if (s.setOperation || s.valuesQuery)
              fail("Db2 ORDER OF requires the FROM scope of a single subselect", DiagnosticCode::InvalidQueryShape);
            OrderItem item;
            item.expression = *inherited;
            s.orderBy.push_back(std::move(item));
            continue;
          }
        }
        auto item = orderItem();
        if (clickHouse) clickHouseOrderFill(item);
        s.orderBy.push_back(std::move(item));
      } catch (const ParseFailure &) {
        if (!recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
        OrderItem item;
        item.expression = makeErrorExpr({itemBegin, current().range.begin});
        s.orderBy.push_back(std::move(item));
        syncToClauseBoundary(/*stopAtComma=*/true, /*stopAtCloseParen=*/true);
        if (!at(",")) break;
      }
    } while (eat(","));
    if (clickHouse) clickHouseInterpolate(s);
    if (siblings) {
      if (!s.hierarchy) s.hierarchy.emplace();
      s.hierarchy->orderSiblingsRange = {begin, previous().range.end};
    }
    if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::OrderByClause, {begin, previous().range.end});
  }
}
void Parser::dmlTail(ModelStatement &s, bool allowLimit) {
  if (eat("WHERE")) {
    const auto whereBegin = previous().range.begin;
    const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
    const bool positioned = syn.supportsPositionedCurrentOf;
    if (positioned && at("CURRENT") && (at("OF", 1) ||
        (nameCompletionProbe_ && tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset))) {
      const auto begin = take().range.begin;
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->keywords = {"OF"};
      expect("OF");
      auto &clause = s.mutExt().currentOf.emplace();
      using Kind = CursorReferenceKind;
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
        nameCompletionProbe_->cursorName = true;
        if (syn.isSqlServer) nameCompletionProbe_->keywords = {"GLOBAL"};
      }
      if (syn.isSqlServer && eat("GLOBAL")) {
        clause.kind = Kind::Global;
        if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
          nameCompletionProbe_->cursorName = true;
      }
      clause.nameOrigin = current().range;
      if (syn.isSqlServer && current().kind == TokenKind::Parameter &&
          !current().value.empty() && current().value.front() == '@') {
        if (clause.kind == Kind::Global)
          fail("GLOBAL requires a cursor name, not a cursor variable");
        const auto variable = take();
        clause.kind = Kind::Variable;
        clause.name = canonicalIdentifier(context_.dialect, variable.value, false);
      } else {
        clause.name = canon(namePart());
      }
      clause.origin = {begin, previous().range.end};
      if (at("AND") || at("OR"))
        fail("WHERE CURRENT OF cannot be combined with another predicate");
    } else {
      s.where = expression();
      requireScalar(s.where);
    }
    if (cstRecorder_ && previous().range.end > whereBegin) cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {whereBegin, previous().range.end});
  }
  rowPreferenceClause(s);
  if ((dmlGrammar().mysql || context_.options.extension == SqlExtension::CockroachDb || syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSqlite || syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isH2) && allowLimit) {
    orderBy(s);
    if (eat("LIMIT")) {
      const auto limitBegin = previous().range.begin;
      s.limit = limitValue();
      s.limitSyntax = LimitSyntax::LimitOffset; if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSqlite) { const bool comma = eat(","); if (comma || eat("OFFSET")) { const auto v = limitValue(); if (comma) { s.offset = s.limit; s.limit = v; s.limitSyntax = LimitSyntax::CommaLimit; } else s.offset = v; } }
      if (cstRecorder_ && previous().range.end > limitBegin) cstRecorder_->recordSpan(cst::SyntaxKind::LimitClause, {limitBegin, previous().range.end});
    }
  }
  beforeWriteReturning(s);
  if (!dmlGrammar().output)
    returning(s); if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSqlite && allowLimit && s.orderBy.empty() && !s.limit && (at("ORDER") || at("LIMIT"))) { orderBy(s); if (eat("LIMIT")) { const auto lb = previous().range.begin; s.limit = limitValue(); s.limitSyntax = LimitSyntax::LimitOffset; if (cstRecorder_ && previous().range.end > lb) cstRecorder_->recordSpan(cst::SyntaxKind::LimitClause, {lb, previous().range.end}); } }
}
void Parser::conflict(ModelStatement &s) {
  if (h2MySqlFamilyMode(context_.options.extension)) {
    const auto offer = [&](std::string_view keyword) {
      if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
    };
    offer("ON DUPLICATE KEY UPDATE");
    if (!eat("ON")) return;
    const auto begin = previous().range.begin;
    offer("DUPLICATE KEY UPDATE");
    expect("DUPLICATE");
    offer("KEY UPDATE");
    expect("KEY");
    offer("UPDATE");
    expect("UPDATE");
    auto &arm = s.conflicts.emplace_back();
    arm.action = ConflictAction::DuplicateKey;
    arm.actionRange.begin = previous().range.begin;
    struct RestoreTarget {
      const ModelTable *&target;
      const ModelTable *previous;
      ~RestoreTarget() { target = previous; }
    } restore{h2DuplicateKeyTarget_, h2DuplicateKeyTarget_};
    h2DuplicateKeyTarget_ = &*s.target;
    do {
      syntaxNode();
      const auto aBegin = current().range.begin;
      noteTableColumn(*s.target);
      const auto name = qualifiedName();
      if (name.size() > 3) fail("H2 duplicate-key update accepts up to three column name parts");
      Assignment assignment;
      assignment.targets.push_back(node(ExprKind::Name, {name.front().range.begin, name.back().range.end}, {}, name, {}));
      expect("=");
      assignment.value = assignmentValue();
      if (cstRecorder_ && previous().range.end > aBegin) cstRecorder_->recordSpan(cst::SyntaxKind::Assignment, {aBegin, previous().range.end});
      arm.assignments.push_back(std::move(assignment));
    } while (eat(","));
    arm.actionRange.end = previous().range.end;
    arm.origin = {begin, arm.actionRange.end};
    if (cstRecorder_ && arm.origin.end > arm.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConflictClause, arm.origin);
    return;
  }
  if (context_.options.extension == SqlExtension::H2Postgres) {
    const auto offer = [&](std::string_view keyword) {
      if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
    };
    offer("ON CONFLICT DO NOTHING");
    if (!eat("ON")) return;
    const auto begin = previous().range.begin;
    offer("CONFLICT DO NOTHING");
    expect("CONFLICT");
    offer("DO NOTHING");
    expect("DO");
    offer("NOTHING");
    expect("NOTHING");
    syntaxNode();
    auto &arm = s.conflicts.emplace_back();
    arm.action = ConflictAction::Nothing;
    arm.origin = {begin, previous().range.end};
    if (cstRecorder_ && arm.origin.end > arm.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConflictClause, arm.origin);
    return;
  }
  if (!at("ON")) return;
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool sqlite = syn.isSqlite;
  if (sqlite && s.insertSource == InsertSource::DefaultValues)
    fail("SQLite DEFAULT VALUES cannot have an UPSERT clause");
  if (sqlite && s.source) {
    const auto &source = astQuery(s.source);
    const auto *query = &source;
    while (query->setOperation) query = &astQuery(query->setOperation->right);
    if (query->from && !query->where && query->groupBy.empty() && !query->having &&
        source.orderBy.empty() && query->orderBy.empty() && !source.limit &&
        !query->limit && query->namedWindows.empty()) {
      const auto &lastRelation = query->relations.at(query->from - 1);
      if (!lastRelation.condition && lastRelation.usingColumns.empty())
        fail("ambiguous SQLite INSERT SELECT before ON CONFLICT; add a WHERE clause to the SELECT");
    }
  }
  const auto grammar = dmlGrammar();
  const bool openGauss = grammar.openGaussDuplicateKey && at("DUPLICATE", 1);
  if (grammar.mysql || openGauss) {
    if (s.conflicts.empty()) s.conflicts.emplace_back();
    auto &arm = s.conflicts.back();
    arm.origin.begin = take().range.begin;
    if (at("CONFLICT"))
      fail("ON CONFLICT / EXCLUDED is PostgreSQL syntax; MySQL requires ON "
           "DUPLICATE KEY UPDATE");
    expect("DUPLICATE");
    expect("KEY");
    expect("UPDATE");
    arm.actionRange.begin = previous().range.begin;
    arm.action = ConflictAction::DuplicateKey;
    if (openGauss && eat("NOTHING")) {
      arm.action = ConflictAction::DuplicateKeyNothing;
    } else {
      OpenGaussConflictScope incoming{*s.target, {}};
      struct RestoreConflictScope {
        OpenGaussConflictScope *&active;
        OpenGaussConflictScope *previous;
        ~RestoreConflictScope() { active = previous; }
      } scope{openGaussConflict_, openGaussConflict_};
      if (openGauss) openGaussConflict_ = &incoming;
      assignments(arm.assignments, true);
      if (openGauss && eat("WHERE")) {
        const auto wb = previous().range.begin;
        arm.where = expression();
        requireScalar(arm.where);
        if (cstRecorder_ && previous().range.end > wb) cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {wb, previous().range.end});
      }
      const auto mode = context_.options.openGaussMode;
      if (!incoming.values.empty() && mode && mode != OpenGaussMode::MySql) {
        std::unordered_set<ExprId> assigned;
        for (const auto &assignment : arm.assignments) assigned.insert(assignment.value);
        for (const auto id : incoming.values) {
          checkStop(context_);
          if (assigned.count(id)) continue;
          const auto &value = astExpr(id);
          context_.report(DiagnosticCode::InvalidQueryShape, value.origin,
                          "VALUES(column) must stand alone in this openGauss compatibility mode");
          throw ParseFailure{};
        }
      }
    }
    if (openGauss && at("RETURNING"))
      fail("openGauss ON DUPLICATE KEY UPDATE does not accept RETURNING");
    arm.actionRange.end = arm.origin.end = previous().range.end;
    if (cstRecorder_ && arm.origin.end > arm.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConflictClause, arm.origin);
    return;
  }
  if (grammar.openGaussDuplicateKey && at("CONFLICT", 1) && !grammar.conflict)
    fail("ON CONFLICT requires openGauss 7 or later; this release supports ON DUPLICATE KEY UPDATE",
         DiagnosticCode::UnsupportedVersion);
  if (!grammar.conflict)
    fail("ON CONFLICT is not available in this dialect",
         DiagnosticCode::UnsupportedSyntax);
  do {
    syntaxNode();
    auto &arm = s.conflicts.emplace_back();
    conflictArm(arm);
    if (!at("ON")) return;
    if (!sqlite) fail("only SQLite supports multiple ON CONFLICT clauses");
    if (arm.targets.empty()) fail("only the final SQLite ON CONFLICT clause may omit its target");
  } while (true);
}
void Parser::conflictArm(ModelConflict &arm) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  expect("ON");
  arm.origin.begin = previous().range.begin;
  expect("CONFLICT");
  if (eat("(")) {
    do {
      syntaxNode();
      auto &target = arm.targets.emplace_back();
      const bool pg = syn.isPostgres;
      target.parenthesized = pg && at("(");
      target.expression = expression(0, false, true);
      requireScalar(target.expression);
      if (pg) {
        const auto &key = astExpr(target.expression);
        if (!target.parenthesized && !(key.kind == ExprKind::Call || key.kind == ExprKind::Cast ||
              key.kind == ExprKind::Extract || (key.kind == ExprKind::Name && key.name.size() == 1)))
          fail("PostgreSQL conflict target expressions require parentheses");
        if (eat("COLLATE")) target.collation = canon(collationName());
        if (nameToken()) {
          target.operatorClass = canon(qualifiedName());
          if (at("(")) for (auto &o : postgresIndexOptions(false)) target.operatorClassOptions.push_back({canon(o.name), std::move(o.argument)});
        }
        if (at("ASC") || at("DESC") || at("NULLS")) fail("ordering is not allowed on a PostgreSQL conflict target");
      } else if (syn.isSqlite) {
        if (eat("COLLATE")) target.collation = canon(collationName());
        if (eat("ASC")) target.sort = ConflictSort::Ascending;
        else if (eat("DESC")) target.sort = ConflictSort::Descending;
        if (at("NULLS")) fail("NULLS FIRST/LAST is not supported on a SQLite conflict target");
      }
    } while (eat(","));
    expect(")");
    if (eat("WHERE")) {
      const auto wb = previous().range.begin;
      arm.targetWhere = expression();
      requireScalar(arm.targetWhere);
      if (cstRecorder_ && previous().range.end > wb) cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {wb, previous().range.end});
    }
  } else if (eat("ON")) {
    if (!syn.isPostgres)
      fail("ON CONSTRAINT is PostgreSQL-specific");
    expect("CONSTRAINT");
    arm.constraint = canon(namePart());
  }
  expect("DO");
  if (eat("NOTHING"))
    arm.action = ConflictAction::Nothing;
  else {
    const auto selectStatus = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresConflictSelect);
    if (at("SELECT") && selectStatus != FeatureStatus::Unavailable) {
      if (selectStatus == FeatureStatus::RequiresNewerVersion)
        fail("ON CONFLICT DO SELECT requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
      arm.action = ConflictAction::Select;
      arm.actionRange.begin = take().range.begin;
      if (eat("FOR")) arm.selectLock = postgresRowLockStrength();
    } else {
      expect("UPDATE");
      arm.actionRange.begin = previous().range.begin;
      expect("SET"); const auto setBegin = previous().range.begin;
      arm.action = ConflictAction::Update;
      if (syn.isPostgres && arm.targets.empty() && arm.constraint.empty())
        fail("PostgreSQL DO UPDATE requires a conflict target");
      assignments(arm.assignments, false); if (cstRecorder_ && previous().range.end > setBegin) cstRecorder_->recordSpan(cst::SyntaxKind::SetClause, {setBegin, previous().range.end});
    }
    if (eat("WHERE")) {
      const auto wb = previous().range.begin;
      arm.where = expression();
      requireScalar(arm.where);
      if (cstRecorder_ && previous().range.end > wb) cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {wb, previous().range.end});
    }
    arm.actionRange.end = previous().range.end;
  }
  arm.origin.end = previous().range.end;
  if (cstRecorder_ && arm.origin.end > arm.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConflictClause, arm.origin);
}
RowLockStrength Parser::postgresRowLockStrength() {
  if (eat("NO")) {
    expect("KEY");
    expect("UPDATE");
    return RowLockStrength::NoKeyUpdate;
  }
  if (eat("KEY")) {
    expect("SHARE");
    return RowLockStrength::KeyShare;
  }
  if (eat("SHARE")) return RowLockStrength::Share;
  expect("UPDATE");
  return RowLockStrength::Update;
}
IdentityOverride Parser::identityOverrideClause() {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (!at("OVERRIDING") || !(usesCoreSqlGrammar(context_.options.extension) || context_.options.extension == SqlExtension::YugabyteDb) ||
      !syn.supportsInsertConflictTargets)
    return IdentityOverride::None;
  if (syn.isPostgres && !context_.options.postgresAtLeast(10))
    fail("OVERRIDING requires PostgreSQL 10 or later", DiagnosticCode::UnsupportedVersion);
  take();
  const bool system = eat("SYSTEM");
  if (!system) expect("USER");
  expect("VALUE");
  if (syn.isHsqlDb && !at("VALUES"))
    fail("HyperSQL OVERRIDING requires an INSERT VALUES source");
  if (at("DEFAULT")) fail("OVERRIDING requires VALUES or an INSERT source query");
  return system ? IdentityOverride::System : IdentityOverride::User;
}
bool Parser::mysqlInsertRowQueryAhead() const {
  // A query suffix makes VALUES ROW a table source. The direct insert form
  // instead permits row defaults and empty tuples.
  std::size_t depth = 0;
  for (std::size_t i = cursor_ + 2; i < tokens_.size(); ++i) {
    if ((i & 255) == 0) checkStop(context_);
    const auto &token = tokens_[i];
    if (token.kind == TokenKind::Symbol) {
      if (token.value == "(") ++depth;
      else if (token.value == ")") {
        if (!depth) return false;
        --depth;
      } else if (token.value == ";") return false;
    } else if (!depth && token.kind == TokenKind::Word) {
      const auto keyword = asciiUpper(token.value);
      if (keyword == "ORDER" || keyword == "LIMIT" || keyword == "UNION" ||
          keyword == "INTERSECT" || keyword == "EXCEPT") return true;
      if (keyword != "ROW") return false;
    }
  }
  return false;
}
ModelStatement Parser::insert(InsertVerb verb) {
  ModelStatement s;
  s.kind = StatementKind::Insert;
  CstSpanGuard insertGuard(*this, cst::SyntaxKind::InsertClause, current().range.begin);
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool sqlite = syn.isSqlite;
  const bool replaceExisting = verb == InsertVerb::Replace;
  const bool cockroachUpsert = verb == InsertVerb::CockroachUpsert;
  s.replaceExisting = replaceExisting && !sqlite;
  if (verb == InsertVerb::NativeUpsert) {
    const auto mode = *nativeUpsertMode();
    s.nativeUpsert = NativeUpsert{mode, take().range, {}};
    if (mode == NativeUpsertMode::YdbReplace) s.replaceExisting = true;
  } else {
    expect(cockroachUpsert ? "UPSERT" : replaceExisting ? "REPLACE" : "INSERT");
  }
  if (cockroachUpsert) s.mutExt().cockroachUpsert = previous().range;
  if (syn.isOracle && (at("ALL") || at("FIRST") || at("WHEN")))
    return oracleMultiInsert();
  const auto g = dmlGrammar();
  if (g.mysql) {
    if ((syn.isNativeMySql || syn.isMariaDb) &&
        eat("DELAYED"))
      s.mutExt().mySqlDelayed = previous().range;
    else if (eat("LOW_PRIORITY"))
      s.modifiers.push_back("LOW_PRIORITY");
    else if ((!replaceExisting || syn.isTiDb) && eat("HIGH_PRIORITY"))
      s.modifiers.push_back("HIGH_PRIORITY");
    if (!replaceExisting && eat("IGNORE"))
      s.modifiers.push_back("IGNORE");
  }
  if (h2MySqlFamilyMode(context_.options.extension) && eat("IGNORE"))
    s.modifiers.push_back("IGNORE");
  if (sqlite && replaceExisting) s.modifiers.push_back("OR REPLACE");
  if (sqlite && !replaceExisting && eat("OR")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (!at("ROLLBACK") && !at("ABORT") && !at("REPLACE") && !at("FAIL") &&
        !at("IGNORE"))
      fail("expected SQLite conflict algorithm");
    s.modifiers.push_back("OR " + asciiUpper(take().value));
  }
  dmlTop(s);
  if (cockroachUpsert && completionNameAhead())
    nameCompletionProbe_->keywords = {"INTO"};
  if (!s.nativeUpsert || s.nativeUpsert->mode != NativeUpsertMode::Hana) {
    if (!g.mysql && !g.output)
      expect("INTO");
    else
      eat("INTO"); if (lexerDialectTraits(context_.dialect).isSparkSql) eat("TABLE");
  }
  ModelTable target;
  target.sourceRange.begin = current().range.begin;
  if (!sqlServerTableVariableName(target, NameCompletionKind::Relation))
    namedTableReference(target, false, NameCompletionKind::Relation);
  oracleDatabaseLinkReference(target);
  mysqlPartitionSelection(target); oraclePartitionSelection(target);
  if ((g.insertTargetAlias || syn.isOracle) && at("AS")) {
    if (!tableAliasWithAS())
      fail("AS is not allowed for Oracle table aliases");
    const auto ab = take().range.begin;
    setTableAlias(target, context_.dialect, namePart()); if (cstRecorder_ && previous().range.end > ab) cstRecorder_->recordSpan(cst::SyntaxKind::TableAliasClause, {ab, previous().range.end});
  } else if (syn.isOracle && nameToken()) {
    setTableAlias(target, context_.dialect, namePart()); if (cstRecorder_ && target.aliasOrigin.end > target.aliasOrigin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TableAliasClause, target.aliasOrigin); }
  sqlServerTableHints(target, SqlServerHintSite::Insert);
  target.sourceRange.end = previous().range.end; if (cstRecorder_ && target.sourceRange.end > target.sourceRange.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.sourceRange);
  s.target = target;
  if (syn.isSapHana && s.nativeUpsert && eat("PARTITION")) { CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, previous().range.begin);
    expect("(");
    s.nativeUpsert->partition = ddlUnsignedInteger();
    expect(")");
  }
  bool explicitColumns = false;
  if (at("(") && !((g.mysql || syn.isCorePostgres || context_.options.extension == SqlExtension::YugabyteDb || syn.isH2 || context_.options.extension == SqlExtension::DuckDb) && queryAhead(1))) {
    explicitColumns = true;
    CstSpanGuard colListGuard(*this, cst::SyntaxKind::InsertColumnList, current().range.begin);
    take();
    if (!g.mysql || !eat(")")) {
      do {
        if (recoveryEnabled_ && recoveryBudgetRemaining() && at(")")) {
          reportDiagnostic(DiagnosticCode::ExpectedToken, current().range, "expected identifier", "identifier");
          if (cstRecorder_) cstRecorder_->recordMissing("identifier", current().range);
          statementRecovered_ = true; break;
        }
        if (s.target->informixLocation) noteTableColumn(*s.target);
        auto col = namePart(); if ((syn.isOracle || g.mysql) && eat(".")) col = namePart(); if (lexerDialectTraits(context_.dialect).isSparkSql && current().kind == TokenKind::Parameter && current().value == "?") take(); while (context_.options.extension == SqlExtension::OpenGauss && (at("[") || at("."))) { if (eat(".")) (void)namePart(true); else { expect("["); (void)expression(); if (eat(",")) (void)expression(); expect("]"); } } s.columns.push_back(canon(col)); s.parseOrigins.ensure().columns.push_back(col.range);
      } while (eat(","));
      expectRecoverable(")");
    }
  }
  if (g.output)
    returning(s);
  if (cockroachUpsert && at("OVERRIDING"))
    fail("CockroachDB UPSERT does not accept an identity override");
  if (verb == InsertVerb::Insert) dialectInsertSourcePrefix(s);
  s.identityOverride = identityOverrideClause();
  const auto rowFeature = featureStatus(context_.dialect, context_.options, SqlFeature::MySqlValuesRow);
  const bool explicitRowAvailable = rowFeature == FeatureStatus::Available;
  const bool explicitRow = rowFeature != FeatureStatus::Unavailable && at("VALUES") && at("ROW", 1);
  if (explicitRow && !explicitRowAvailable)
    fail("VALUES ROW requires MySQL 8.0.19 or later", DiagnosticCode::UnsupportedVersion);
  if (eat("DEFAULT")) {
    CstSpanGuard valuesGuard(*this, cst::SyntaxKind::ValuesClause, previous().range.begin);
    if (!g.defaultValues)
      fail("DEFAULT VALUES is not available in this dialect",
           DiagnosticCode::UnsupportedSyntax);
    expect("VALUES");
    s.insertSource = InsertSource::DefaultValues;
  } else if (explicitRow && mysqlInsertRowQueryAhead()) {
    s.insertSource = InsertSource::Query;
    s.source = storeQuery(select(false, true));
  } else if (at("VALUES") || (g.mysql && at("VALUE"))) {
    const bool offerRow = explicitRowAvailable && at("VALUES");
    CstSpanGuard valuesGuard(*this, cst::SyntaxKind::ValuesClause, current().range.begin);
    take();
    if (offerRow && completionNameAhead()) {
      nameCompletionProbe_->keywords = {"ROW", "("};
      nameCompletionProbe_->keywordPunctuation = true;
    }
    if (!dialectInsertValues(s)) writeValues(s, g.mysql, g.multiValues, explicitRow);
  } else if ((g.mysql || syn.isH2) && eat("SET")) {
    CstSpanGuard setGuard(*this, cst::SyntaxKind::SetClause, previous().range.begin);
    if (explicitColumns) fail("INSERT SET cannot be combined with an explicit column list");
    s.insertSource = InsertSource::Assignments;
    if (syn.isH2) {
      do {
        syntaxNode();
        noteTableColumn(*s.target);
        CstSpanGuard assignGuard(*this, cst::SyntaxKind::Assignment, current().range.begin);
        const auto column = namePart();
        Assignment assignment;
        assignment.targets.push_back(node(ExprKind::Name, column.range, {}, {column}, {}));
        expect("=");
        assignment.value = assignmentValue();
        s.assignments.push_back(std::move(assignment));
      } while (eat(","));
    } else {
      assignments(s.assignments, false);
    }
  } else if (lexerDialectTraits(context_.dialect).isSparkSql && eat("TABLE")) {
    ModelStatement q; ModelTable src; src.sourceRange.begin = current().range.begin; setTableName(src, context_.dialect, referencedName(NameCompletionKind::Relation)); src.sourceRange.end = previous().range.end; q.projections.push_back({node(ExprKind::Star, src.sourceRange, "*", {}, {}), {}}); q.tables.push_back(std::move(src)); ModelRelation rel; rel.table = 0; rel.range = q.tables[0].sourceRange; q.relations.push_back(std::move(rel)); q.from = 1; s.insertSource = InsertSource::Query; s.source = storeQuery(std::move(q));
  } else if (queryAhead()) {
    s.insertSource = InsertSource::Query;
    const bool parens = !syn.isMySqlOrMariaDb && eat("(");
    s.source = storeQuery(select(parens, true));
    if (parens)
      expect(")");
  } else
    fail("expected VALUES, a query, or DEFAULT VALUES");
  if (g.mysql && !replaceExisting &&
      (s.insertSource == InsertSource::Values || s.insertSource == InsertSource::Assignments) &&
      eat("AS")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::AliasClause, previous().range.begin);
    if (explicitRow) fail("MySQL row aliases use VALUES (...) or SET");
    if (!syn.isExactMySql && !syn.isTiDb)
      fail("VALUES/SET row aliases require the MySQL dialect", DiagnosticCode::UnsupportedSyntax);
    auto &incoming = s.conflicts.emplace_back();
    incoming.rowAlias = canon(declaredAlias());
    if (eat("(")) {
      do {
        if (incoming.columnAliases.size() >= context_.options.limits.columnsPerQuery)
          fail("inserted row column-alias budget exceeded", DiagnosticCode::ResourceLimit);
        incoming.columnAliases.push_back(canon(declaredAlias()));
      } while (eat(","));
      expect(")");
      const auto width = s.insertSource == InsertSource::Values
                             ? s.rows.front().size() : s.assignments.size();
      if (incoming.columnAliases.size() != width)
        fail("inserted row column aliases must match the number of inserted values");
    }
  }
  if (s.replaceExisting && at("ON"))
    fail("REPLACE cannot have an ON DUPLICATE KEY UPDATE clause");
  if (cockroachUpsert && at("ON"))
    fail("CockroachDB UPSERT uses the primary key and cannot specify ON CONFLICT");
  if (s.nativeUpsert)
    nativeUpsertTail(s);
  else if (!s.replaceExisting && !cockroachUpsert)
    conflict(s);
  if (!g.output)
    returning(s);
  return s;
}
void Parser::writeValues(ModelStatement &statement, bool allowEmpty, bool multiple, bool explicitRow) {
  statement.insertSource = InsertSource::Values;
  do {
    if (explicitRow) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ROW"};
      expect("ROW");
    } else if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isH2) {
      eat("ROW");
    }
    CstSpanGuard rowGuard(*this, cst::SyntaxKind::ParenthesizedGroup, current().range.begin);
    expect("(");
    std::vector<ExprId> row;
    if (!eat(")")) {
      do {
        if (auto err = recoverMissingExpression(current().range.begin, /*stopAtComma=*/true, /*stopAtCloseParen=*/true)) { row.push_back(*err); continue; }
        const auto cell = assignmentValue();
        if (explicitRow) requireScalar(cell);
        row.push_back(cell);
      } while (eat(","));
      expectRecoverable(")");
    }
    if (row.empty() && !allowEmpty)
      fail("empty VALUES row is only available in MySQL mode");
    statement.rows.push_back(std::move(row));
    if (at(",") && !multiple) {
      const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
      if (syn.isFirebird)
        fail("Firebird INSERT VALUES requires a single row");
      if (syn.isOracle)
        fail("multi-row VALUES is unavailable in the Oracle 19c baseline", DiagnosticCode::UnsupportedSyntax);
      fail("this VALUES statement requires a single row", DiagnosticCode::UnsupportedSyntax);
    }
  } while (eat(",") || (context_.options.extension == SqlExtension::XuguDb && at("(")));
}
ModelStatement Parser::defaultUpdate() {
  ModelStatement s;
  s.kind = StatementKind::Update;
  CstSpanGuard updateGuard(*this, cst::SyntaxKind::UpdateClause, current().range.begin);
  expect("UPDATE");
  const auto g = dmlGrammar();
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (g.mysql) {
    if (eat("LOW_PRIORITY"))
      s.modifiers.push_back("LOW_PRIORITY");
    else if (syn.isTiDb && eat("HIGH_PRIORITY"))
      s.modifiers.push_back("HIGH_PRIORITY");
    if (eat("IGNORE"))
      s.modifiers.push_back("IGNORE");
  }
  if (syn.isSqlite && eat("OR")) {
    if (!at("ROLLBACK") && !at("ABORT") && !at("REPLACE") && !at("FAIL") &&
        !at("IGNORE"))
      fail("expected SQLite conflict algorithm");
    s.modifiers.push_back("OR " + take().value);
  }
  dmlTop(s);
  if (g.mysql) {
    fromClause(s);
    s.target = s.tables.front();
    s.targetInTables = true;
  } else
    s.target = table(JoinKind::First,true,false,SqlServerHintSite::Update); if (cstRecorder_ && s.target->sourceRange.end > s.target->sourceRange.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, s.target->sourceRange);
  if (syn.isCorePostgres &&
      at("FOR") && at("PORTION", 1))
    fail("PostgreSQL does not support FOR PORTION OF in released versions", DiagnosticCode::UnsupportedSyntax);
  s.mutExt().db2BusinessPortion = db2WritePortion();
  expect("SET");
  const bool oracle = syn.isOracle;
  {
    CstSpanGuard setGuard(*this, cst::SyntaxKind::SetClause, previous().range.begin);
    assignments(s.assignments, g.qualifiedAssignment, oracle ? &*s.target : nullptr, /*updateSet=*/true);
  }
  if (g.output)
    returning(s);
  if (g.updateFrom && at("FROM")) {
    if (oracle && !context_.options.oracleAtLeast(23))
      fail("UPDATE FROM requires Oracle Database 23ai or later", DiagnosticCode::UnsupportedVersion);
    {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::FromClause, current().range.begin);
      take();
      fromClause(s);
    }
    if (context_.options.extension == SqlExtension::H2Postgres && s.tables.size() != 1)
      fail("H2 PostgreSQL mode UPDATE FROM supports only one source", DiagnosticCode::UnsupportedSyntax);
  }
  dmlTail(s, s.tables.size() <= 1);
  return s;
}
ModelStatement Parser::deleteStatement() {
  ModelStatement s;
  s.kind = StatementKind::Delete;
  CstSpanGuard deleteGuard(*this, cst::SyntaxKind::DeleteClause, current().range.begin);
  expect("DELETE");
  const auto g = dmlGrammar();
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool oracle = syn.isOracle;
  if (g.mysql) {
    bool low=false,quick=false,ignore=false,high=false;
    if (syn.isTiDb) {
      low=eat("LOW_PRIORITY"); high=!low && eat("HIGH_PRIORITY");
      quick=eat("QUICK");
      ignore=eat("IGNORE");
    } else {
      // MySQL/MariaDB accept these flags in any order, including duplicates.
      // OceanBase places IGNORE before its repeatable QUICK/LOW_PRIORITY list.
      if (syn.isOceanBase) ignore=eat("IGNORE");
      while (at("LOW_PRIORITY") || at("QUICK") ||
             (!syn.isOceanBase && at("IGNORE"))) {
        if (eat("LOW_PRIORITY")) low=true;
        else if (eat("QUICK")) quick=true;
        else { expect("IGNORE"); ignore=true; }
      }
    }
    if (low) s.modifiers.push_back("LOW_PRIORITY");
    if (high) s.modifiers.push_back("HIGH_PRIORITY");
    if (quick) s.modifiers.push_back("QUICK");
    if (ignore) s.modifiers.push_back("IGNORE");
  }
  dmlTop(s);
  if (syn.isAccess && eat("*")) s.modifiers.push_back("ACCESS DELETE STAR");
  if (g.mysql && !at("FROM")) {
    QualifiedName firstTarget;
    do {
      auto target = qualifiedName(true);
      if (!target.back().quoted && target.back().text == "*") target.pop_back();
      if (firstTarget.empty()) firstTarget = target;
      s.parseOrigins.ensure().deleteTargets.push_back({target.front().range.begin, target.back().range.end});
      s.deleteTargets.push_back(canon(target));
    } while (eat(","));
    expect("FROM");
    fromClause(s);
    s.targetInTables = true;
    ModelTable target;
    setTableName(target, context_.dialect, firstTarget);
    target.sourceRange = target.sourceNameOrigin; if (cstRecorder_ && target.sourceRange.end > target.sourceRange.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.sourceRange);
    s.target = target;
  } else {
    {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::FromClause, current().range.begin);
      if (!g.output && !oracle && !g.deleteFromOptional) expect("FROM");
      else eat("FROM");
      if (g.mysql && at("(")) fail("DELETE requires a named target table");
      s.target = table(JoinKind::First,false,g.mysql,SqlServerHintSite::Delete); if (cstRecorder_ && s.target->sourceRange.end > s.target->sourceRange.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, s.target->sourceRange);
    }
    if (syn.isCorePostgres &&
        at("FOR") && at("PORTION", 1))
      fail("PostgreSQL does not support FOR PORTION OF in released versions", DiagnosticCode::UnsupportedSyntax);
    s.mutExt().db2BusinessPortion = db2WritePortion();
    const auto oracleDirect = featureStatus(context_.dialect, context_.options, SqlFeature::OracleDirectDelete);
    if (oracleDirect == FeatureStatus::Available && nameCompletionProbe_ &&
        (completionNameAhead() || (!s.target->alias.empty() && s.target->aliasOrigin.begin == nameCompletionProbe_->offset))) {
      nameCompletionProbe_->keywords = {"FROM", "USING", "WHERE", "RETURNING"};
    }
    const bool wildcard=g.mysql && s.target->name.back()=="*" && !(s.target->name.size()==1 && s.target->nameFrontQuoted);
    if (wildcard) s.target->name.pop_back();
    if (g.mysql && (at(",") || at("USING")) && !s.target->alias.empty())
      fail("multi-table DELETE targets name existing aliases; they cannot declare aliases");
    if (g.mysql && (at(",") || at("USING") || wildcard) && !s.target->partitionSelection.empty())
      fail("partition selection belongs to the source table in a multi-table DELETE");
    if (g.mysql && (at(",") || at("USING") || wildcard) && !s.target->indexHints.empty())
      fail("index hints belong to the source table in a multi-table DELETE");
    if (wildcard && !at(",") && !at("USING"))
      fail("a DELETE target wildcard requires a multi-table DELETE form");
    if (g.output)
      returning(s);
    if (g.mysql && at(",")) {
      s.deleteTargets.push_back(s.target->name); s.parseOrigins.ensure().deleteTargets.push_back(s.target->sourceNameOrigin);
      while (eat(",")) {
        auto target = qualifiedName(true);
        if (!target.back().quoted &&
            target.back().text == "*")
          target.pop_back();
        s.parseOrigins.ensure().deleteTargets.push_back({target.front().range.begin, target.back().range.end}); s.deleteTargets.push_back(canon(target));
      }
      expect("USING"); const auto ub = previous().range.begin;
      fromClause(s); if (cstRecorder_ && previous().range.end > ub) cstRecorder_->recordSpan(cst::SyntaxKind::UsingClause, {ub, previous().range.end});
      s.targetInTables = true;
    } else if ((g.output || g.deleteSecondFrom) && eat("FROM")) {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::FromClause, previous().range.begin);
      fromClause(s);
    } else if (oracle && (at("FROM") || at("USING"))) {
      if (oracleDirect == FeatureStatus::Unavailable)
        fail("direct joined DELETE is unavailable for this Oracle-compatible dialect", DiagnosticCode::UnsupportedSyntax);
      if (oracleDirect != FeatureStatus::Available)
        fail("DELETE with a direct join requires Oracle Database 23ai or later", DiagnosticCode::UnsupportedVersion);
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::FromClause, current().range.begin);
      take();
      fromClause(s);
    } else if (g.deleteUsing && eat("USING")) {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::UsingClause, previous().range.begin);
      fromClause(s);
    } else if (g.mysql && eat("USING")) {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::UsingClause, previous().range.begin);
      s.deleteTargets.push_back(s.target->name); s.parseOrigins.ensure().deleteTargets.push_back(s.target->sourceNameOrigin);
      fromClause(s);
      s.targetInTables = true;
    }
    if (syn.isMariaDb && s.deleteTargets.empty() && !s.target->alias.empty() &&
        !context_.options.mariaDbAtLeast(11, 6)) {
      if (nameCompletionProbe_ && s.target->aliasOrigin.begin == nameCompletionProbe_->offset &&
          previous().range.begin == nameCompletionProbe_->offset)
        returning(s);
      fail("single-table DELETE aliases require MariaDB 11.6 or later");
    }
  }
  dmlTail(s, s.deleteTargets.empty() || syn.isMariaDb);
  return s;
}
} // namespace quesail::sql::compiler
