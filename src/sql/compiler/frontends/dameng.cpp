#include "frontends_oracle.hpp"
#include "../dialects/dialect_ast_parser.hpp"

namespace quesail::sql::compiler {

bool DamengParser::callAhead() const {
  if (at("CALL")) return true;
  // DMSQL accepts a direct invocation. Keep a lone word out of the
  // statement dispatcher: without a qualifier or argument list it is
  // indistinguishable from a mistyped statement keyword.
  return !at("EXEC") && !at("EXECUTE") && nameToken() && (at("(", 1) || at(".", 1) || at("@", 1));
}

ModelStatement DamengParser::callStatement() {
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::CallStatement, current().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::Call;
  auto &syntax = statement.mutExt().damengCall.emplace();
  syntax.explicitCall = eat("CALL");
  const auto rawRoutine = referencedName(NameCompletionKind::Procedure);
  statement.routine = canon(rawRoutine);
  if (statement.routine.size() > 3)
    fail("Dameng module calls expect [schema.][package.]module");
  if (at("@")) statement.mutExt().oracleRoutineLink = damengModuleLink();
  syntax.parenthesized = eat("(");
  if (!syntax.parenthesized || eat(")")) return statement;

  std::unordered_set<std::string> used;
  do {
    const auto value = callArgument(rawRoutine, statement.arguments.size(), used,
                                    true, bool(statement.ext().oracleRoutineLink));
    requireScalar(value);
    statement.arguments.push_back(value);
  } while (eat(","));
  expect(")");
  return statement;
}

// Unlike an Oracle global database name, a DMSQL link is one identifier.
// Preserve quoted case and never bind the remote module to a local overload.
std::shared_ptr<const OracleDatabaseLinkReference> Parser::damengModuleLink() {
  const auto begin = current().range.begin;
  expect("@");
  noteReferencedName(NameCompletionKind::OracleDatabaseLink);
  const auto part = namePart();
  return std::make_shared<const OracleDatabaseLinkReference>(OracleDatabaseLinkReference{
      canonicalIdentifier(context_.dialect, part.text, part.quoted),
      {begin, part.range.end}});
}

bool DamengParser::sessionStatementAhead() const {
  return at("SET") && at("IDENTITY_INSERT", 1);
}

ModelStatement DamengParser::sessionStatement() {
  const auto begin = current().range.begin;
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DamengIdentityInsertStatement, begin);
  expect("SET");
  expect("IDENTITY_INSERT");
  ModelStatement statement;
  statement.kind = StatementKind::DamengIdentityInsert;
  auto &setting = statement.mutExt().damengIdentityInsert.emplace();
  const auto rawTable = referencedName(NameCompletionKind::Table);
  if (rawTable.size() > 2)
    fail("Dameng IDENTITY_INSERT expects [schema.]table");
  setting.tableOrigin = {rawTable.front().range.begin, rawTable.back().range.end};
  setting.table = canon(rawTable);
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON", "OFF"};
  setting.enabled = eat("ON");
  if (!setting.enabled) {
    expect("OFF");
    if (at("WITH")) fail("WITH REPLACE NULL requires IDENTITY_INSERT ON");
  }
  if (setting.enabled) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH REPLACE NULL"};
    if (eat("WITH")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"REPLACE NULL"};
      expect("REPLACE");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"NULL"};
      expect("NULL");
      setting.replaceNull = true;
    }
  }
  setting.origin = {begin, previous().range.end};
  return statement;
}

bool DamengParser::customTableOption(ModelDdl &ddl) {
  if (damengStorageOption(ddl)) return true;
  const auto cstBegin = current().range.begin;
  if (at("COMPRESS")) {
    take();
    if (eat("FOR")) { (void)eat("QUERY"); (void)eat("ARCHIVE"); (void)eat("HIGH"); (void)eat("LOW"); (void)eat("OLTP"); }
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
    return true;
  }
  if (at("DISTRIBUTED") && at("BY", 1)) {
    take(); take();
    if (eat("FULLY") || eat("RANDOM") || eat("REPLICATED")) {
      if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
      return true;
    }
    if (eat("HASH")) {
      expect("(");
      do { (void)namePart(); } while (eat(","));
      expect(")");
      if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
      return true;
    }
    if (at("(")) {
      take();
      do { (void)namePart(); } while (eat(","));
      expect(")");
      if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
      return true;
    }
  }
  if (at("ENCRYPT")) {
    CstSpanGuard encGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
    take();
    if (eat("WITH")) {
      const auto kind = current().kind;
      if (kind != TokenKind::Word && kind != TokenKind::Identifier && kind != TokenKind::String)
        fail("Dameng ENCRYPT WITH requires an algorithm name");
      take();
    }
    if (eat("BY")) {
      const auto kind = current().kind;
      if (kind != TokenKind::String && kind != TokenKind::Word && kind != TokenKind::Identifier)
        fail("Dameng ENCRYPT BY requires a key identifier or string literal");
      // Do not retain credentials in AST or diagnostics.
      take();
    }
    return true;
  }
  return OracleParser::customTableOption(ddl);
}

void DamengParser::customIndexTail(ModelDdl &ddl) {
  const auto cstBegin = current().range.begin;
  bool consumed = false;
  for (;;) {
    if (damengStorageOption(ddl)) {
      consumed = true;
    } else if (eat("LEXER")) {
      (void)namePart();
      consumed = true;
    } else if (eat("SYNC")) {
      if (eat("(")) {
        int depth = 1;
        while (depth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++depth;
          else if (at(")")) { if (--depth == 0) break; }
          take();
        }
        expect(")");
      }
      consumed = true;
    } else if (eat("GLOBAL") || eat("LOCAL") || eat("ONLINE") || eat("NOSORT") ||
               eat("SORT") || eat("REVERSE") || eat("INVISIBLE") || eat("VISIBLE") ||
               eat("UNUSABLE") || eat("LOGGING") || eat("NOLOGGING") ||
               eat("NOCOMPRESS") || eat("NOPARALLEL")) {
      consumed = true;
    } else if (eat("TABLESPACE")) {
      (void)namePart();
      consumed = true;
    } else if (eat("PARALLEL") || eat("COMPRESS")) {
      if (current().kind == TokenKind::Number) (void)ddlUnsignedInteger();
      consumed = true;
    } else if (eat("PCTFREE") || eat("INITRANS") || eat("MAXTRANS")) {
      (void)ddlUnsignedInteger();
      consumed = true;
    } else {
      break;
    }
  }
  if (consumed && cstRecorder_ && previous().range.end > cstBegin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
}

bool DamengParser::damengStorageOption(ModelDdl &ddl) {
  if (!at("STORAGE")) return false;
  if (ddl.damengStorage) fail("duplicate Dameng STORAGE clause");
  const auto begin = current().range.begin;
  CstSpanGuard storageGuard(*this, cst::SyntaxKind::StorageClause, begin);
  (void)take();
  expect("(");
  if (at(")")) fail("Dameng STORAGE clause cannot be empty");

  BasicDamengStorage<std::string> storage;
  const auto positiveInteger = [&](std::string_view option) {
    const auto value = ddlUnsignedInteger();
    if (value == 0)
      fail("Dameng STORAGE " + std::string(option) + " requires a positive integer",
           DiagnosticCode::InvalidQueryShape);
    return value;
  };
  const auto offerOptions = [&] {
    if (!completionNameAhead()) return;
    auto &choices = nameCompletionProbe_->keywords;
    if (!storage.tablespace) choices.emplace_back("ON");
    if (!storage.clusterBtr) choices.emplace_back("CLUSTERBTR");
    if (!storage.initial) choices.emplace_back("INITIAL");
    if (!storage.next) choices.emplace_back("NEXT");
    if (!storage.minExtents) choices.emplace_back("MINEXTENTS");
    if (!storage.fillFactor) choices.emplace_back("FILLFACTOR");
    if (!storage.branch && !storage.noBranch) {
      choices.emplace_back("BRANCH");
      choices.emplace_back("NOBRANCH");
    }
    if (!storage.withCounter) {
      choices.emplace_back("WITHOUT COUNTER");
      choices.emplace_back("WITH COUNTER");
    }
    if (!storage.usingLongRow) {
      choices.emplace_back("USING LONG ROW");
      choices.emplace_back("WITHOUT LONG ROW");
    }
    if (!storage.section) choices.emplace_back("SECTION");
    if (!storage.fileSize) choices.emplace_back("FILESIZE");
    if (!storage.hashPartMap) choices.emplace_back("HASHPARTMAP");
    if (!storage.cache) choices.emplace_back("CACHE");
    if (!storage.statNone) choices.emplace_back("STAT NONE");
  };

  do {
    offerOptions();
    if (eat("ON")) {
      if (storage.tablespace) fail("duplicate ON in Dameng STORAGE clause");
      storage.tablespace = canon(namePart());
    } else if (eat("CLUSTERBTR")) {
      if (storage.clusterBtr) fail("duplicate CLUSTERBTR in Dameng STORAGE clause");
      storage.clusterBtr = true;
    } else if (eat("INITIAL")) {
      if (storage.initial) fail("duplicate INITIAL in Dameng STORAGE clause");
      storage.initial = positiveInteger("INITIAL");
    } else if (eat("NEXT")) {
      if (storage.next) fail("duplicate NEXT in Dameng STORAGE clause");
      storage.next = positiveInteger("NEXT");
    } else if (eat("MINEXTENTS")) {
      if (storage.minExtents) fail("duplicate MINEXTENTS in Dameng STORAGE clause");
      storage.minExtents = positiveInteger("MINEXTENTS");
    } else if (eat("FILLFACTOR")) {
      if (storage.fillFactor) fail("duplicate FILLFACTOR in Dameng STORAGE clause");
      const auto value = ddlUnsignedInteger();
      if (value > 100)
        fail("Dameng STORAGE FILLFACTOR must be between 0 and 100",
             DiagnosticCode::InvalidQueryShape);
      storage.fillFactor = value;
    } else if (eat("BRANCH")) {
      if (storage.branch || storage.noBranch) fail("conflicting BRANCH option in Dameng STORAGE clause");
      expect("(");
      const auto first = positiveInteger("BRANCH");
      expect(",");
      const auto second = positiveInteger("BRANCH");
      expect(")");
      storage.branch = {first, second};
    } else if (eat("NOBRANCH")) {
      if (storage.branch || storage.noBranch) fail("conflicting BRANCH option in Dameng STORAGE clause");
      storage.noBranch = true;
    } else if (eat("WITHOUT")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"COUNTER", "LONG ROW"};
      if (eat("COUNTER")) {
        if (storage.withCounter) fail("duplicate COUNTER option in Dameng STORAGE clause");
        storage.withCounter = false;
      } else if (eat("LONG")) {
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"ROW"};
        expect("ROW");
        if (storage.usingLongRow) fail("duplicate LONG ROW option in Dameng STORAGE clause");
        storage.usingLongRow = false;
      } else {
        fail("expected COUNTER or LONG ROW after WITHOUT in Dameng STORAGE");
      }
    } else if (eat("WITH")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"COUNTER"};
      expect("COUNTER");
      if (storage.withCounter) fail("duplicate COUNTER option in Dameng STORAGE clause");
      storage.withCounter = true;
    } else if (eat("USING")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"LONG ROW"};
      expect("LONG");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ROW"};
      expect("ROW");
      if (storage.usingLongRow) fail("duplicate LONG ROW option in Dameng STORAGE clause");
      storage.usingLongRow = true;
    } else if (eat("SECTION")) {
      if (storage.section) fail("duplicate SECTION in Dameng STORAGE clause");
      expect("(");
      storage.section = positiveInteger("SECTION");
      expect(")");
    } else if (eat("FILESIZE")) {
      if (storage.fileSize) fail("duplicate FILESIZE in Dameng STORAGE clause");
      expect("(");
      storage.fileSize = positiveInteger("FILESIZE");
      expect(")");
    } else if (eat("HASHPARTMAP")) {
      if (storage.hashPartMap) fail("duplicate HASHPARTMAP in Dameng STORAGE clause");
      expect("(");
      storage.hashPartMap = positiveInteger("HASHPARTMAP");
      expect(")");
    } else if (eat("CACHE")) {
      if (storage.cache) fail("duplicate CACHE in Dameng STORAGE clause");
      storage.cache = ddlUnsignedInteger();
    } else if (eat("STAT")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"NONE"};
      expect("NONE");
      if (storage.statNone) fail("duplicate STAT NONE in Dameng STORAGE clause");
      storage.statNone = true;
    } else {
      fail("unknown Dameng STORAGE option");
    }
  } while (eat(","));
  expect(")");
  storage.origin = {begin, previous().range.end};
  ddl.damengStorage = std::make_shared<const BasicDamengStorage<std::string>>(std::move(storage));
  return true;
}

bool DamengParser::alterDialectDdl(ModelStatement &, ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords.push_back("AUTO_INCREMENT");
    nameCompletionProbe_->keywords.push_back("STORAGE");
  }
  if (damengStorageOption(ddl)) return true;
  return damengAutoIncrementOption(ddl);
}

bool DamengParser::contextualIdentifier(std::string_view word) const {
  const auto u = asciiUpper(word);
  return u == "COMMENT" || u == "CACHE" || u == "OFFSET" || u == "START" ||
         u == "PERCENT" || u == "ROW" || u == "ROWS" || u == "SKIP" ||
         u == "OPTION" || u == "OUTPUT" || u == "FIRST" || u == "FILTER" ||
         u == "NULLS" || u == "MODEL" || u == "ENGINE" || u == "CHARSET" ||
         u == "OPERATOR" || u == "AT";
}

bool DamengParser::nameToken() const {
  return OracleParser::nameToken() || (at("OVER") && !at("(", 1));
}

bool DamengParser::customAliasBoundary() const {
  return (at("START") && at("WITH", 1)) ||
         (at("OFFSET") && cursor_ + 1 < tokens_.size() && !at(",", 1) && !at(";", 1) && !at(")", 1) &&
          !at("FROM", 1) && !at("WHERE", 1) && !at("GROUP", 1) && !at("HAVING", 1) && !at("ORDER", 1) &&
          !at("UNION", 1) && !at("INTERSECT", 1) && !at("EXCEPT", 1) && !at("MINUS", 1) &&
          !at("LIMIT", 1) && !at("FETCH", 1) && !at("FOR", 1) && tokens_[cursor_ + 1].kind != TokenKind::End) ||
         (at("OVER") && at("(", 1)) ||
         (at("FILTER") && at("(", 1)) ||
         (at("AT") && (at("TIME", 1) || at("LOCAL", 1))) ||
         (at("SKIP") && at("LOCKED", 1)) ||
         (at("NULLS") && (at("FIRST", 1) || at("LAST", 1))) ||
         (at("ROW") && (at("ONLY", 1) || at("WITH", 1))) ||
         (at("ROWS") && (at("ONLY", 1) || at("WITH", 1) || at("FETCH", 1) ||
                         at("BETWEEN", 1) || at("UNBOUNDED", 1) || at("CURRENT", 1))) ||
         (at("PERCENT") && (at("ROW", 1) || at("ROWS", 1) || at("WITH", 1)));
}

Parser::DmlGrammar DamengParser::dmlGrammar() const {
  auto grammar = OracleParser::dmlGrammar();
  grammar.multiValues = true;
  grammar.updateFrom = true;
  grammar.defaultValues = true;
  return grammar;
}

ExprId DamengParser::limitValue() {
  if (!eat("(")) return Parser::defaultLimitValue();
  const auto value = expression();
  requireScalar(value);
  expect(")");
  return value;
}

void DamengParser::selectPrefix(ModelStatement &query) {
  if (completionNameAhead()) {
    auto &choices = nameCompletionProbe_->expressionKeywords;
    choices = query.distinct ? std::vector<std::string>{"TOP"} :
                               std::vector<std::string>{"TOP", "DISTINCT", "UNIQUE"};
  }
  if (!eat("TOP")) return;
  CstSpanGuard limGuard(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
  query.limitSyntax = LimitSyntax::Top;
  const auto first = Parser::limitValue();
  if (eat(",")) {
    query.offset = first;
    query.limit = Parser::limitValue();
  } else {
    query.limit = first;
  }
  if (eat("PERCENT")) query.limitUnit = RowLimitUnit::Percent;
  if (eat("WITH")) {
    expect("TIES");
    query.limitWithTies = true;
  }
}

void DamengParser::beforeSelectOrder(ModelStatement &query) {
  if (at("LIMIT")) pagination(query);
}

void DamengParser::queryTail(ModelStatement &query) {
  if (at("FOR")) {
    Parser::lockingRead(query);
    pagination(query);
  } else {
    Parser::queryTail(query);
  }
  if (at("FOR")) fail("DM8 allows only one FOR clause per query");
}

void DamengParser::lockingRead(ModelStatement &query) {
  if (completionNameAhead()) nameCompletionProbe_->additiveTailKeywords = {"FOR READ ONLY", "FOR UPDATE"};
  if (nameCompletionProbe_ && at("FOR") && cursor_ + 1 < tokens_.size() &&
      tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset)
    nameCompletionProbe_->keywords = {"READ ONLY", "UPDATE"};
  if (!at("FOR") || !at("READ", 1)) {
    OracleParser::lockingRead(query);
    return;
  }
  const auto begin = take().range.begin;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::RowLockClause, begin);
  expect("READ");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ONLY"};
  expect("ONLY");
  query.mutExt().damengReadOnly = SourceRange{begin, previous().range.end};
}

ModelStatement DamengParser::dialectExplain() {
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::ExplainStatement, current().range.begin);
  expect("EXPLAIN");
  ModelStatement result;
  result.kind = StatementKind::Explain;
  auto &explain = result.mutExt().damengExplain.emplace();
  explain.origin.begin = previous().range.begin;
  if (completionNameAhead())
    nameCompletionProbe_->keywords = {"AS", "FOR", "SELECT", "WITH", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"};
  if (eat("AS")) {
    explain.planName = canon(namePart());
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"FOR"};
    expect("FOR");
    explain.structured = true;
  } else {
    explain.structured = eat("FOR");
  }
  if (explain.structured && completionNameAhead())
    nameCompletionProbe_->keywords = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "DELETE FROM"};
  explain.origin.end = previous().range.end;
  if (!queryAhead() && !at("UPDATE") && !at("INSERT") && !at("DELETE") && !at("MERGE"))
    fail("Dameng EXPLAIN expects SELECT, INSERT, UPDATE, DELETE or MERGE");
  auto target = statement();
  if (target.kind != StatementKind::Select && target.kind != StatementKind::Insert &&
      target.kind != StatementKind::Update && target.kind != StatementKind::Delete &&
      target.kind != StatementKind::Merge)
    fail("Dameng EXPLAIN cannot plan this statement");
  result.source = storeQuery(std::move(target));
  return result;
}

void DamengParser::pagination(ModelStatement &query) {
  if (query.limitSyntax != LimitSyntax::None && (at("LIMIT") || at("OFFSET") || at("FETCH")))
    fail("DM8 allows only one row-limiting clause per query");
  if (at("LIMIT")) {
    limitOffset(query, true, false);
  } else if (eat("OFFSET")) {
    // DM8 recognizes both OFFSET n LIMIT m and the standard OFFSET n ROWS.
    query.offset = Parser::limitValue();
    if (eat("LIMIT")) {
      query.limit = Parser::limitValue();
      query.limitSyntax = LimitSyntax::LimitOffset;
    } else {
      if (!eat("ROW")) expect("ROWS");
      query.limitSyntax = LimitSyntax::Fetch;
      OracleParser::pagination(query);
    }
  } else if (at("FETCH")) {
    OracleParser::pagination(query);
  }
}

std::optional<ModelStatement> DamengParser::dialectStatement() {
  if (at("DECLARE")) return DialectAstParser::parseRoutineBlock(*this, false);
  if (at("BEGIN") && !at("TRANSACTION", 1) && !at("WORK", 1) && !at(";", 1) &&
      cursor_ + 1 < tokens_.size()) {
    return DialectAstParser::parseRoutineBlock(*this, false);
  }
  if (at("CREATE")) {
    const std::size_t off = (at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("FUNCTION", off) || at("PROCEDURE", off) || at("TRIGGER", off))
      return DialectAstParser::parseRoutineBlock(*this, false);
    if (at("PACKAGE", off) && !at("BODY", off + 1)) {
      auto cp = makeCheckpoint();
      std::shared_ptr<const ModelPackage> parsedPackage;
      try {
        auto pkgStmt = Parser::packageStatement();
        if (context_.diagnostics.size() == cp.savedDiagnosticsCount() && pkgStmt.package)
          parsedPackage = std::move(pkgStmt.package);
      } catch (const ParseFailure &) {
      }
      if (parsedPackage) cp.restoreCursorAndCst();
      else cp.restore();
      auto stmt = DialectAstParser::parseRoutineBlock(*this, true);
      if (parsedPackage) stmt.package = std::move(parsedPackage);
      cp.commit();
      return stmt;
    }
    if ((at("PACKAGE", off) && at("BODY", off + 1)) || (at("TYPE", off) && at("BODY", off + 1)))
      return DialectAstParser::parseRoutineBlock(*this, true);
    if (at("HUGE", off) && at("TABLE", off + 1))
      return DialectAstParser::parseAdminDdl(*this);
    if (at("CONTEXT", off) && at("INDEX", off + 1))
      return DialectAstParser::parseAdminDdl(*this);
    if (at("CLUSTER", off) && (at("INDEX", off + 1) || (at("UNIQUE", off + 1) && at("INDEX", off + 2))))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("GRANT") || at("REVOKE")) {
    bool isObjectPriv = false;
    std::size_t privEnd = 1;
    int parenDepth = 0;
    for (std::size_t i = 1; cursor_ + i < tokens_.size(); ++i) {
      if (at("(", i)) { ++parenDepth; continue; }
      if (at(")", i)) { if (parenDepth > 0) --parenDepth; continue; }
      if (parenDepth != 0) continue;
      if (at(";", i)) { privEnd = i; break; }
      if (at("ON", i)) { isObjectPriv = true; break; }
      if (at("TO", i) || at("FROM", i)) { privEnd = i; break; }
      privEnd = i + 1;
    }
    if (!isObjectPriv) {
      parenDepth = 0;
      for (std::size_t j = 1; j < privEnd && cursor_ + j < tokens_.size(); ++j) {
        if (at("(", j)) { ++parenDepth; continue; }
        if (at(")", j)) { if (parenDepth > 0) --parenDepth; continue; }
        if (parenDepth != 0) continue;
        if (at("CREATE", j)) {
          const std::size_t next = (j + 1 < privEnd && at("ANY", j + 1)) ? j + 2 : j + 1;
          if (next < privEnd && at("FUNCTION", next)) {
            advanceCursorTo(cursor_ + j);
            fail("Dameng has no standalone CREATE FUNCTION system privilege; use CREATE PROCEDURE");
          }
          if (next < privEnd && at("TYPE", next)) {
            advanceCursorTo(cursor_ + j);
            fail("Dameng has no standalone CREATE TYPE system privilege; use CREATE PACKAGE");
          }
        }
      }
    }
    return DialectAstParser::parseGrantRevoke(*this);
  }
  if (at("SET") && at("SCHEMA", 1))
    return DialectAstParser::parseSession(*this);
  if (at("PURGE") && (at("TABLE", 1) || at("INDEX", 1) || at("RECYCLEBIN", 1) ||
                      at("DBA_RECYCLEBIN", 1) || at("TABLESPACE", 1)))
    return DialectAstParser::parseMaintenance(*this);
  if (at("CHECKPOINT") && at("(", 1))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("BACKUP") || at("RESTORE")) &&
      (at("DATABASE", 1) || at("TABLESPACE", 1) || at("TABLE", 1) || at("ARCHIVELOG", 1)))
    return DialectAstParser::parseMaintenance(*this);
  if (at("FLASHBACK") && at("TABLE", 1))
    return DialectAstParser::parseMaintenance(*this);
  if (at("ALTER") && at("SYSTEM", 1))
    return DialectAstParser::parseSession(*this);
  if (at("ALTER") && at("SESSION", 1) &&
      (at("ADVISE", 2) || at("ENABLE", 2) || at("DISABLE", 2) || at("FORCE", 2)))
    return DialectAstParser::parseSession(*this);
  if (at("ALTER") && at("CONTEXT", 1))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) && at("AUDIT", 1) && at("POLICY", 2))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("COMMENT") && at("ON", 1) &&
      (at("VIEW", 2) || at("INDEX", 2) || (at("MATERIALIZED", 2) && at("VIEW", 3))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && at("DATABASE", 1) && !at("LINK", 2))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("SHUTDOWN"))
    return DialectAstParser::parseMaintenance(*this);
  if (at("DROP") && at("PACKAGE", 1) &&
      ((at("IF", 2) && at("EXISTS", 3)) ||
       (at("BODY", 2) && at("IF", 3) && at("EXISTS", 4))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("AUDIT") || at("NOAUDIT"))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && (at("INDEX", 1) || at("VIEW", 1) || (at("MATERIALIZED", 1) && at("VIEW", 2))))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("TABLESPACE", 1) || at("SCHEMA", 1) || at("ROLE", 1) || at("PROFILE", 1) || at("USER", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("CREATE") || at("DROP")) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("CONTEXT", off) || at("DIRECTORY", off) || at("TYPE", off) || at("DOMAIN", off))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if ((at("CREATE") || at("DROP")) &&
      ((at("MATERIALIZED", 1) && at("VIEW", 2) && at("LOG", 3)) ||
       (at("DATABASE", 1) && at("LINK", 2)) ||
       (at("PUBLIC", 1) && at("DATABASE", 2) && at("LINK", 3))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("CREATE") || at("DROP")) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("PUBLIC", off) && (at("SYNONYM", off + 1) || at("LINK", off + 1))) ||
        at("SYNONYM", off) || at("LINK", off))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("ALTER") && at("TABLE", 1)) {
    std::size_t off = 2;
    while (cursor_ + off + 1 < tokens_.size() && at(".", off + 1)) off += 2;
    ++off;
    if (cursor_ + off < tokens_.size() && at("MOVE", off))
      return DialectAstParser::parseAdminDdl(*this);
    if (cursor_ + off + 1 < tokens_.size() &&
        (at("ADD", off) || at("DROP", off) || at("TRUNCATE", off) ||
         at("SPLIT", off) || at("MERGE", off) || at("EXCHANGE", off) ||
         at("MODIFY", off)) &&
        (at("PARTITION", off + 1) || at("SUBPARTITION", off + 1)))
      return DialectAstParser::parseAdminDdl(*this);
    for (std::size_t i = off; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("EXCEPTIONS", i) && at("INTO", i + 1))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("TRUNCATE") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("PARTITION", i) || at("SUBPARTITION", i))
        return DialectAstParser::parseMaintenance(*this);
  }
  return OracleParser::dialectStatement();
}

} // namespace quesail::sql::compiler
