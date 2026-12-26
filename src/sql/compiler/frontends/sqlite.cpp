#include "frontends_other.hpp"
#include <unordered_set>
namespace quesail::sql::compiler {
void CloudflareD1Parser::validateDialectStatement(const ModelStatement &statement) {
  if (statement.kind != StatementKind::Transaction) return;
  context_.report(DiagnosticCode::UnsupportedSyntax, statement.origin,
                  "Cloudflare D1 manages transactions through its batch API");
  throw ParseFailure{};
}
bool Parser::sqliteJoinOperator(JoinKind &kind, bool &natural, bool &comma) {
  if (eat(",")) {
    kind = JoinKind::Cross;
    comma = true;
    return true;
  }
  if (eat("JOIN")) {
    kind = JoinKind::Inner;
    return true;
  }
  bool left = false, right = false, inner = false, outer = false, cross = false;
  unsigned attributes = 0;
  while (at("LEFT") || at("RIGHT") || at("FULL") || at("OUTER") || at("INNER") || at("CROSS") || at("NATURAL")) {
    if (++attributes > 3) fail("SQLite JOIN accepts at most three join attributes");
    if (eat("LEFT")) left = true;
    else if (eat("RIGHT")) right = true;
    else if (eat("FULL")) left = right = true;
    else if (eat("OUTER")) outer = true;
    else if (eat("INNER")) inner = true;
    else if (eat("CROSS")) cross = true;
    else { expect("NATURAL"); natural = true; }
  }
  if (!attributes) return false;
  if (((left || right || outer) && (inner || cross)) || (outer && !left && !right))
    fail("contradictory SQLite join attributes");
  expect("JOIN");
  kind = left && right ? JoinKind::Full : left ? JoinKind::Left : right ? JoinKind::Right :
         cross ? JoinKind::Cross : JoinKind::Inner;
  return true;
}
ModelStatement Parser::defaultPragmaStatement() {
  fail("PRAGMA requires the SQLite frontend", DiagnosticCode::UnsupportedSyntax);
}
ModelStatement Parser::sqliteMaintenanceStatement() {
  CstSpanGuard cst(*this, cst::SyntaxKind::SqliteMaintenanceStatement, current().range.begin);
  ModelStatement result;
  result.kind = StatementKind::SqliteMaintenance;
  auto &operation = result.sqliteMaintenance.emplace();
  if (eat("ANALYZE")) operation.action = SqliteMaintenanceAction::Analyze;
  else if (eat("REINDEX")) operation.action = SqliteMaintenanceAction::Reindex;
  else expect("VACUUM");
  const bool vacuum = operation.action == SqliteMaintenanceAction::Vacuum;
  const auto targetName = [&]() {
    if (current().kind != TokenKind::String) return namePart();
    const auto token = take();
    context_.identifierRanges.push_back(token.range);
    return NamePart{token.value, true, token.range};
  };
  if ((!vacuum || !at("INTO")) && (nameToken() || current().kind == TokenKind::String)) {
    operation.targetRange.begin = current().range.begin;
    operation.target.push_back(canon(targetName()));
    if (eat(".")) {
      if (vacuum) fail("SQLite VACUUM accepts a schema name without a table qualifier");
      operation.target.push_back(canon(targetName()));
    }
    operation.targetRange.end = previous().range.end;
    if (at(".")) fail("SQLite maintenance object names permit at most a schema qualifier");
  }
  if (vacuum && eat("INTO")) {
    operation.filename = expression();
    requireScalar(operation.filename);
  }
  if (current().kind != TokenKind::End && !at(";"))
    fail("unexpected token after SQLite maintenance arguments");
  return result;
}
ModelStatement Parser::defaultTriggerStatement() {
  fail("trigger grammar is unavailable for this dialect", DiagnosticCode::UnsupportedSyntax);
}
ModelStatement SQLiteParser::triggerStatement() {
  CstSpanGuard cst(*this, cst::SyntaxKind::TriggerClause, current().range.begin);
  ModelStatement result;
  result.kind = StatementKind::Trigger;
  auto trigger = std::make_shared<ModelTrigger>();
  trigger->drop = eat("DROP");
  if (!trigger->drop) {
    expect("CREATE");
    trigger->temporary = eat("TEMP") || eat("TEMPORARY");
  }
  expect("TRIGGER");
  if (eat("IF")) {
    if (!trigger->drop) expect("NOT");
    expect("EXISTS");
    trigger->ifGuard = true;
  }
  trigger->name = canon(qualifiedName());
  if (trigger->name.size() > 2) fail("SQLite trigger name permits only a database qualifier");
  if (!trigger->drop) {
    if (eat("BEFORE")) trigger->timing = TriggerTiming::Before;
    else if (eat("AFTER")) trigger->timing = TriggerTiming::After;
    else if (eat("INSTEAD")) {
      expect("OF");
      trigger->timing = TriggerTiming::InsteadOf;
    }
    if (eat("INSERT")) trigger->event = TriggerEvent::Insert;
    else if (eat("DELETE")) trigger->event = TriggerEvent::Delete;
    else {
      expect("UPDATE");
      trigger->event = TriggerEvent::Update;
      if (eat("OF")) do {
        syntaxNode();
        const auto col = namePart();
        trigger->updateColumns.push_back(canon(col));
        trigger->updateColumnOrigins.push_back(col.range);
      } while (eat(","));
    }
    expect("ON");
    const auto rawTarget = referencedName(NameCompletionKind::Relation);
    if (rawTarget.size() > 2) fail("SQLite trigger target permits only a database qualifier");
    trigger->targetOrigin = {rawTarget.front().range.begin, rawTarget.back().range.end};
    trigger->target = canon(rawTarget);
    if (eat("FOR")) {
      expect("EACH");
      expect("ROW");
      trigger->explicitRow = true;
    }
    if (eat("WHEN")) {
      trigger->when = expression();
      requireScalar(trigger->when);
    }
    expect("BEGIN");
    trigger->compound = true;
    do {
      if (!at("SELECT") && !at("INSERT") && !at("UPDATE") && !at("DELETE"))
        fail("SQLite trigger body requires a SELECT, INSERT, UPDATE or DELETE step");
      if (trigger->body.size() >= context_.options.limits.statements)
        fail("SQLite trigger step limit exceeded", DiagnosticCode::ResourceLimit);
      auto step = statement();
      if (step.target && step.target->name.size() != 1)
        fail("SQLite trigger DML targets must be unqualified", DiagnosticCode::InvalidQueryShape);
      if (step.target && !step.target->indexHints.empty()) {
        context_.report(DiagnosticCode::InvalidQueryShape, step.target->indexHints.front().origin,
                        "SQLite trigger UPDATE and DELETE targets cannot use index clauses");
        throw ParseFailure{};
      }
      if (!step.returning.empty() || step.insertSource == InsertSource::DefaultValues ||
          ((step.kind == StatementKind::Update || step.kind == StatementKind::Delete) &&
           (!step.orderBy.empty() || step.limit || step.offset)))
        fail("SQLite trigger steps do not allow RETURNING, DEFAULT VALUES or UPDATE/DELETE pagination",
             DiagnosticCode::InvalidQueryShape);
      expect(";");
      trigger->body.push_back(astAddQuery(std::move(step)));
    } while (!eat("END"));
  }
  result.trigger = std::move(trigger);
  return result;
}
void Parser::defaultCreateVirtualTable(ModelDdl &) {
  fail("CREATE VIRTUAL TABLE requires the SQLite frontend", DiagnosticCode::UnsupportedSyntax);
}
void SQLiteParser::createVirtualTable(ModelDdl &ddl) {
  CstSpanGuard cst(*this, cst::SyntaxKind::CreateTableClause, current().range.begin);
  expect("TABLE");
  ddl.object = ObjectKind::Table;
  ifNotExists(ddl);
  const auto tableName = qualifiedName();
  if (tableName.size() > 2) fail("SQLite virtual table name permits only a database qualifier");
  setDdlName(ddl, context_.dialect, tableName);
  expect("USING");
  auto module = std::make_shared<BasicVirtualTable<std::string>>();
  if (current().kind == TokenKind::String) {
    const auto token = take();
    context_.identifierRanges.push_back(token.range);
    module->module = canon(NamePart{token.value, true, token.range});
  } else {
    module->module = canon(namePart());
  }
  if (eat("(")) {
    module->argumentList = true;
    if (!eat(")")) {
      do {
        syntaxNode();
        const auto begin = current().range.begin;
        auto end = begin;
        std::size_t depth = 0;
        while (depth || (!at(")") && !at(","))) {
          if (current().kind == TokenKind::End || at(";")) fail("unclosed SQLite module argument list");
          if (at("(")) {
            if (++depth > context_.options.limits.nesting)
              fail("SQLite module argument nesting limit exceeded", DiagnosticCode::ResourceLimit);
          } else if (at(")")) --depth;
          end = take().range.end;
        }
        module->arguments.push_back({context_.source.text().substr(begin,end-begin), {begin,end}});
      } while (eat(","));
      expect(")");
    }
  }
  ddl.virtualTable = std::move(module);
}
std::optional<Diagnostic> validateVirtualTableArgument(std::string_view payload, std::function<bool()> shouldStop) {
  LanguageOptions options;
  options.shouldStop = std::move(shouldStop);
  if (payload.size() > options.limits.sourceBytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, {}, "SQLite module argument byte limit exceeded"};
  Compilation compilation(Dialect::SQLite, std::string(payload), options, "<virtual table module argument>");
  try { lex(compilation, true); } catch (const CompilationAborted &) {}
  if (!compilation.diagnostics.empty()) return compilation.diagnostics.front();
  std::size_t depth = 0;
  for (const auto &token : compilation.tokens) {
    if (options.shouldStop && options.shouldStop())
      return Diagnostic{DiagnosticCode::Stopped, {}, "SQLite module argument validation stopped"};
    if (token.kind == TokenKind::Comment && token.range.end == payload.size() &&
        payload.substr(token.range.begin, 2) == "--")
      return Diagnostic{DiagnosticCode::InvalidQueryShape, {}, "line comment would hide the SQLite module separator"};
    if (token.kind != TokenKind::Symbol) continue;
    if (token.value == "(") {
      if (++depth > options.limits.nesting)
        return Diagnostic{DiagnosticCode::ResourceLimit, {}, "SQLite module argument nesting limit exceeded"};
    } else if (token.value == ")" && depth) --depth;
    else if (token.value == ")" || token.value == ";" || (token.value == "," && !depth))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, {}, "invalid separator or unbalanced SQLite module argument"};
  }
  if (depth) return Diagnostic{DiagnosticCode::InvalidQueryShape, {}, "unclosed SQLite module argument"};
  return {};
}
ModelStatement SQLiteParser::pragmaStatement() {
  expect("PRAGMA");
  CstSpanGuard cst(*this, cst::SyntaxKind::PragmaStatement, previous().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::Pragma;
  auto &pragma = statement.pragma.emplace();
  // These words have no identifier fallback in the PRAGMA name production.
  // ON, DELETE and DEFAULT are additionally allowed as bare argument values.
  const auto pragmaName = [&]() {
    if (current().kind == TokenKind::Identifier || current().kind == TokenKind::String) return true;
    if (current().kind != TokenKind::Word) return false;
    static const std::unordered_set<std::string> reserved{
        "ADD", "ALL", "ALTER", "AND", "AS", "AUTOINCREMENT", "BETWEEN", "CASE", "CHECK",
        "COLLATE", "COMMIT", "CONSTRAINT", "CREATE", "DEFAULT", "DEFERRABLE", "DELETE",
        "DISTINCT", "DROP", "ELSE", "ESCAPE", "EXCEPT", "EXISTS", "FOREIGN", "FROM", "GROUP", "HAVING",
        "IN", "INDEX", "INSERT", "INTERSECT", "INTO", "IS", "ISNULL", "JOIN", "LIMIT", "NOT", "NOTHING",
        "NOTNULL", "NULL", "ON", "OR", "ORDER", "PRIMARY", "REFERENCES", "RETURNING",
        "SELECT", "SET", "TABLE", "THEN", "TO", "TRANSACTION", "UNION", "UNIQUE", "UPDATE", "USING",
        "VALUES", "WHEN", "WHERE"};
    return !reserved.count(asciiUpper(current().value));
  };
  const auto readName = [&]() {
    if (!pragmaName()) fail("expected a SQLite PRAGMA name");
    const auto token = take();
    context_.identifierRanges.push_back(token.range);
    return NamePart{token.value, token.kind != TokenKind::Word, token.range};
  };
  pragma.name.push_back(canon(readName()));
  if (eat(".")) pragma.name.push_back(canon(readName()));
  if (eat("=")) pragma.style = PragmaArgumentStyle::Assignment;
  else if (eat("(")) pragma.style = PragmaArgumentStyle::Parenthesized;
  else return statement;
  if (current().kind == TokenKind::Number || at("+") || at("-")) {
    const auto begin = current().range.begin;
    std::string sign;
    if (at("+") || at("-")) sign = take().value;
    if (current().kind != TokenKind::Number) fail("expected a signed number in SQLite PRAGMA");
    const auto number = take();
    auto value = node(ExprKind::Number, number.range, number.value, {}, {});
    if (!sign.empty()) value = node(ExprKind::Unary, {begin,number.range.end}, std::move(sign), {}, {value});
    pragma.argument = value;
  } else {
    if (!pragmaName() && !at("ON") && !at("DELETE") && !at("DEFAULT"))
      fail("expected a name or signed number in SQLite PRAGMA");
    const auto token = take();
    pragma.argument = node(ExprKind::String, token.range, token.value, {}, {});
  }
  if (pragma.style == PragmaArgumentStyle::Parenthesized) expect(")");
  return statement;
}
Parser::DdlGrammar SQLiteParser::ddlGrammar() const {
  DdlGrammar g;
  g.sqlite = true;
  return g;
}
Parser::DmlGrammar SQLiteParser::dmlGrammar() const {
  DmlGrammar g;
  g.defaultExpression = false;
  g.updateFrom = true;
  g.conflict = true;
  g.insertTargetAlias = true;
  g.returning = true;
  return g;
}
void SQLiteParser::pagination(ModelStatement &s) {
  if (!eat("LIMIT")) {
    if (at("OFFSET")) fail("SQLite OFFSET requires a preceding LIMIT");
    return;
  }
  CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
  const auto value=[&] {
    if (at("ALL")) fail("SQLite LIMIT does not have an ALL keyword form");
    const auto id=expression();
    requireScalar(id);
    return id;
  };
  s.limit=value();
  s.limitSyntax=LimitSyntax::LimitOffset;
  if (eat(",")) {
    s.offset=s.limit;
    s.limit=value();
    s.limitSyntax=LimitSyntax::CommaLimit;
  } else if (eat("OFFSET")) s.offset=value();
  if (at(",") || at("OFFSET")) fail("SQLite pagination contains an extra offset or count");
}
std::pair<std::string, int> SQLiteParser::binaryOperator() const {
  if (at("GLOB") || at("REGEXP") || at("MATCH"))
    return {current().value, 60};
  if (at("=="))
    return {"=", Parser::precedence("=")};
  if (at("<<") || at(">>"))
    return {current().value, 80};
  if (at("&") || at("|"))
    return {current().value, 75};
  if (at("||") || at("->") || at("->>"))
    return {at("||") ? "CONCAT" : current().value, 100};
  if (at("%"))
    return {"%", 90};
  return Parser::binaryOperator();
}
int SQLiteParser::precedence(std::string_view op) const {
  if (op == "IS" || op == "=" || op == "!=" || op == "<>" ||
      op == "LIKE" || op == "GLOB" || op == "REGEXP" || op == "MATCH" ||
      op == "IN" || op == "BETWEEN")
    return 60;
  if (op == "<" || op == ">" || op == "<=" || op == ">=")
    return 70;
  if (op == "&" || op == "|") return 75;
  if (op == "<<" || op == ">>") return 80;
  return Parser::defaultPrecedence(op);
}
bool SQLiteParser::customTableOption(ModelDdl &) {
  if (eat("STRICT")) {
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, previous().range);
    return true;
  }
  if (eat("WITHOUT")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    expect("ROWID");
    return true;
  }
  return false;
}
ExprId SQLiteParser::specializedValue() {
  if (at("RAISE") && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (eat("IGNORE") || eat("ROLLBACK") || eat("ABORT") || eat("FAIL")) {
      const auto act = previous();
      args.push_back(node(ExprKind::String, act.range, asciiUpper(act.value), {}, {}));
    } else {
      args.push_back(expression());
    }
    if (eat(",")) args.push_back(expression());
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"RAISE", false, tok.range}}, std::move(args));
  }
  if ((at("GLOB") || at("LIKE")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    do {
      args.push_back(expression());
    } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  return Parser::specializedValue();
}
bool SQLiteParser::customTableElement(ModelDdl &) {
  const std::size_t off = at("CONSTRAINT") ? 2 : 0;
  std::size_t scan = off;
  if (at("PRIMARY", scan) && at("KEY", scan + 1)) scan += 2;
  else if (at("UNIQUE", scan) || at("CHECK", scan)) ++scan;
  else return false;
  if (cursor_ + scan >= tokens_.size() || !at("(", scan)) return false;
  int depth = 1;
  ++scan;
  while (depth > 0 && cursor_ + scan < tokens_.size()) {
    if (at("(", scan)) ++depth;
    else if (at(")", scan)) --depth;
    ++scan;
  }
  if (cursor_ + scan + 1 >= tokens_.size() || !at("ON", scan) || !at("CONFLICT", scan + 1)) return false;
  if (eat("CONSTRAINT")) (void)namePart();
  CstSpanGuard cst(*this, cst::SyntaxKind::ConflictClause, current().range.begin);
  if (!eat("UNIQUE") && !eat("CHECK")) { expect("PRIMARY"); expect("KEY"); }
  expect("(");
  depth = 1;
  while (depth > 0 && current().kind != TokenKind::End) {
    if (at("(")) ++depth;
    else if (at(")")) --depth;
    take();
  }
  expect("ON");
  expect("CONFLICT");
  if (!eat("ROLLBACK") && !eat("ABORT") && !eat("FAIL") && !eat("IGNORE"))
    expect("REPLACE");
  return true;
}
bool SQLiteParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &col) {
  if (at("AS") && at("(", 1)) {
    take();
    expect("(");
    col.generated = expression();
    requireScalar(col.generated);
    expect(")");
    if (eat("STORED")) col.stored = true;
    else if (eat("VIRTUAL")) col.stored = false;
    return true;
  }
  if (eat("AUTOINCREMENT")) {
    col.identity = IdentityKind::AutoIncrement;
    return true;
  }
  if (eat("ASC") || eat("DESC")) return true;
  if (at("ON") && at("CONFLICT", 1)) {
    CstSpanGuard cst(*this, cst::SyntaxKind::ConflictClause, current().range.begin);
    take();
    take();
    if (!eat("ROLLBACK") && !eat("ABORT") && !eat("FAIL") && !eat("IGNORE"))
      expect("REPLACE");
    return true;
  }
  return false;
}
bool SQLiteParser::contextualIdentifier(std::string_view word) const {
  static const std::unordered_set<std::string> allowed{
      "OVER", "PARTITION", "ABORT", "ACTION", "AFTER", "BEFORE", "CONFLICT", "FAIL", "IGNORE",
      "REPLACE", "ROLLBACK", "TEMP", "TEMPORARY", "WITHOUT", "STRICT",
      "ROWID", "FIRST", "LAST", "NULLS", "KEY", "MODEL", "SOME", "MATCH", "SHARE", "VIEW", "OFFSET", "TYPE"};
  return allowed.count(asciiUpper(word)) != 0;
}
ExprId SQLiteParser::dialectPredicate(ExprId left, int minimum) {
  if (minimum <= precedence("GLOB") && at("NOT") &&
      (at("GLOB", 1) || at("REGEXP", 1) || at("MATCH", 1))) {
    const auto begin = astExpr(left).origin.begin;
    take();
    const auto op = "NOT " + asciiUpper(take().value);
    const auto rhs = expression(precedence("GLOB") + 1);
    requireScalar(rhs);
    if (cstRecorder_ && previous().range.end > begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::BinaryExpression, {begin, previous().range.end});
    return node(ExprKind::Binary, {begin, previous().range.end}, op, {}, {left, rhs});
  }
  if (minimum > precedence("IN")) return 0;
  const bool negated = at("NOT") && at("IN", 1) && !at("(", 2);
  const bool plain = at("IN") && !at("(", 1);
  if (!plain && !negated) return 0;
  const std::size_t off = negated ? 2 : 1;
  if (cursor_ + off >= tokens_.size()) return 0;
  const auto &next = tokens_[cursor_ + off];
  if (next.kind != TokenKind::Word && next.kind != TokenKind::Identifier) return 0;
  const auto begin = astExpr(left).origin.begin;
  if (negated) take();
  expect("IN");
  auto tbl = referencedName(NameCompletionKind::Relation);
  ExprId rhs = 0;
  if (eat("(")) {
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    rhs = node(ExprKind::Call, {tbl.front().range.begin, previous().range.end}, {},
                std::move(tbl), std::move(args));
  } else {
    const SourceRange rng{tbl.front().range.begin, tbl.back().range.end};
    rhs = node(ExprKind::String, rng, std::string(context_.source.slice(rng)), {}, {});
  }
  return node(ExprKind::In, {begin, previous().range.end},
               negated ? "NOT IN" : "IN", {}, {left, rhs});
}
bool SQLiteParser::dialectRowSourceAhead() const {
  if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier) return false;
  if (!at("(", 1)) return false;
  return !at("JSON_EACH") && !at("JSON_TREE") && !at("JSONB_EACH") && !at("JSONB_TREE") &&
         !at("VALUES") && !at("LATERAL") &&
         !at("TABLE") && !at("SELECT") && !at("WITH");
}
ModelTable SQLiteParser::dialectRowSource() {
  ModelTable source;
  source.sourceRange.begin = current().range.begin;
  setTableName(source, context_.dialect, {namePart()});
  expect("(");
  if (!at(")")) do { (void)expression(); } while (eat(","));
  expect(")");
  if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  source.sourceRange.end = previous().range.end;
  return source;
}
} // namespace quesail::sql::compiler
