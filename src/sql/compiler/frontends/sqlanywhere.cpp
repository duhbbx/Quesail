#include "frontends_mysql.hpp"
#include "frontends_other.hpp"
#include "frontends_postgres.hpp"
#include "frontends_sqlserver.hpp"

#include <algorithm>
#include <array>

namespace quesail::sql::compiler {
namespace {

bool limitKeywordIn(std::string_view options) {
  while (!options.empty()) {
    const auto comma = options.find(',');
    auto keyword = options.substr(0, comma);
    const auto first = keyword.find_first_not_of(" \r\n\t");
    if (first != std::string_view::npos) {
      const auto last = keyword.find_last_not_of(" \r\n\t");
      if (asciiUpper(keyword.substr(first, last - first + 1)) == "LIMIT") return true;
    }
    if (comma == std::string_view::npos) break;
    options.remove_prefix(comma + 1);
  }
  return false;
}
} // namespace

bool sqlAnywhereLimitInKeywordList(std::string_view list) { return limitKeywordIn(list); }

std::string decodeSqlAnywhereQuoted(std::string_view raw, bool identifier, bool sapIq) {
  const auto hex = [](char digit) -> int {
    if (digit >= '0' && digit <= '9') return digit - '0';
    if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
    if (digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
    return -1;
  };
  const auto quote = raw.front();
  raw.remove_prefix(1);
  raw.remove_suffix(1);
  std::string decoded;
  decoded.reserve(raw.size());
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const auto ch = raw[i];
    if (i + 1 < raw.size() && (ch == quote || (sapIq && identifier && ch == '\'')) && raw[i + 1] == ch) {
      decoded += ch;
      ++i;
      continue;
    }
    if (!identifier && ch == '\\' && i + 1 < raw.size()) {
      const auto next = raw[i + 1];
      if (next == '\\' || next == 'n') {
        decoded += next == 'n' ? '\n' : '\\';
        ++i;
        continue;
      }
      if ((next == 'x' || next == 'X') && i + 3 < raw.size()) {
        const auto upper = hex(raw[i + 2]), lower = hex(raw[i + 3]);
        if (upper >= 0 && lower >= 0) {
          decoded += static_cast<char>(upper * 16 + lower);
          i += 3;
          continue;
        }
      }
    }
    decoded += ch;
  }
  return decoded;
}

SqlAnywhereParser::SqlAnywhereParser(Compilation &context)
    : Parser(context), quotedIdentifier_(context.options.sqlAnywhereQuotedIdentifier),
      limitReserved_(context.options.sqlAnywhereLimitKeyword),
      limitExcluded_(context.options.sqlAnywhereLimitNonKeyword) {
  hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement & a0) { static_cast<SqlAnywhereParser &>(p).writeStatementTail(a0); };
  hooks_.ddl.customColumnGeneration = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<SqlAnywhereParser &>(p).customColumnGeneration(a0); };
  hooks_.stmt.beforeStatementParsed = +[](Parser &p) { static_cast<SqlAnywhereParser &>(p).beforeStatementParsed(); };
  hooks_.stmt.afterStatementParsed = +[](Parser &p, const ModelStatement & a0) { static_cast<SqlAnywhereParser &>(p).afterStatementParsed(a0); };
  hooks_.stmt.dmlTop = +[](Parser &p, ModelStatement & a0) { static_cast<SqlAnywhereParser &>(p).dmlTop(a0); };
  caps_.allowsGlobalTemporaryTables = true;
  hooks_.ddl.allowsCreateOrReplace = +[](const Parser &p, ObjectKind a0) -> bool { return static_cast<const SqlAnywhereParser &>(p).allowsCreateOrReplace(a0); };
  hooks_.ddl.createTableQueryTail = +[](Parser &p, ModelDdl & a0) { static_cast<SqlAnywhereParser &>(p).createTableQueryTail(a0); };
}

Parser::DmlGrammar SqlAnywhereParser::dmlGrammar() const {
  auto grammar = DmlGrammar{};
  grammar.updateFrom = grammar.qualifiedAssignment = true;
  grammar.deleteFromOptional = grammar.deleteSecondFrom = true;
  return grammar;
}

bool SqlAnywhereParser::nameToken() const {
  if (at("LIMIT")) return !limitReserved_ || limitExcluded_;
  if (at("TOP") || at("FIRST")) return false;
  const auto &token = current();
  if ((token.kind == TokenKind::Word || token.kind == TokenKind::Identifier) && token.value.size() > 128)
    return false;
  if (token.kind == TokenKind::Identifier &&
      std::any_of(token.value.begin(), token.value.end(), [](unsigned char ch) {
        return ch < 32 || ch == 127 || ch == '"' || ch == '\\' || ch == '[' || ch == ']' || ch == 96;
      }))
    return false;
  return Parser::nameToken();
}

bool SqlAnywhereParser::customAliasBoundary() const {
  if (at("FOR") || at("OPTION")) return true;
  if (!at("LIMIT") || cursor_ + 1 >= tokens_.size()) return false;
  const auto kind = tokens_[cursor_ + 1].kind;
  return (limitReserved_ && !limitExcluded_) || kind == TokenKind::Number ||
         kind == TokenKind::Parameter || at("(", 1);
}

void SqlAnywhereParser::beforeStatementParsed() {
  if (quotedIdentifier_ == context_.options.sqlAnywhereQuotedIdentifier) return;
  auto original = std::lower_bound(context_.tokens.begin(), context_.tokens.end(), current().range.begin,
      [](const Token &token, std::size_t start) { return token.range.begin < start; });
  for (std::size_t i = cursor_; i < tokens_.size() && !at(";", i - cursor_); ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    auto &token = tokens_[i];
    if (token.kind != TokenKind::Identifier && token.kind != TokenKind::String) continue;
    const auto raw = context_.source.slice(token.range);
    if (raw.empty() || raw.front() != '"') continue;
    token.kind = quotedIdentifier_ ? TokenKind::Identifier : TokenKind::String;
    token.value = decodeSqlAnywhereQuoted(raw, quotedIdentifier_, context_.options.extension == SqlExtension::SapIq);
    while (original != context_.tokens.end() && original->range.begin < token.range.begin) ++original;
    if (original != context_.tokens.end() && original->range.begin == token.range.begin) *original = token;
  }
}

std::optional<ModelStatement> SqlAnywhereParser::dialectStatement() {
  if (at("DECLARE") && at("LOCAL", 1) && at("TEMPORARY", 2) && at("TABLE", 3)) {
    CstSpanGuard cst(*this, cst::SyntaxKind::CreateTableClause, current().range.begin);
    expect("DECLARE");
    ModelStatement statement;
    statement.kind = StatementKind::Create;
    auto &ddl = statement.ddl.emplace();
    createDdl(statement, ddl);
    ddl.sqlAnywhereTemporaryTable->scope = SqlAnywhereTemporaryScope::DeclaredLocal;
    return statement;
  }
  if (at("CREATE") && (at("VARIABLE", 1) || (at("DATABASE", 1) && at("VARIABLE", 2)) ||
      (at("OR", 1) && at("REPLACE", 2) && (at("VARIABLE", 3) || (at("DATABASE", 3) && at("VARIABLE", 4))))))
    return createVariable();
  if (at("DROP") && (at("VARIABLE", 1) || (at("DATABASE", 1) && at("VARIABLE", 2))))
    return variable(SqlAnywhereVariableAction::Drop);
  if (!at("SET")) return {};
  if (at("OPTION", 1) || (at("TEMPORARY", 1) && at("OPTION", 2)) || at("QUOTED_IDENTIFIER", 1)) {
    const auto begin = take().range.begin;
    const bool temporary = eat("TEMPORARY");
    return sessionOption(begin, temporary, eat("OPTION"));
  }
  if (at("=", 2) || (at(".", 2) && at("=", 4))) return variable(SqlAnywhereVariableAction::Assign);
  return {};
}

ModelStatement SqlAnywhereParser::sessionOption(std::size_t begin, bool temporary, bool option) {
  CstSpanGuard cst(*this, cst::SyntaxKind::SqlAnywhereSessionStatement, begin);
  ModelStatement statement;
  statement.kind = StatementKind::SqlAnywhereSetOption;
  auto &setting = statement.mutExt().sqlAnywhereSetting.emplace();
  setting.origin.begin = begin;
  setting.temporary = temporary || !option;
  if (option && at("PUBLIC") && at(".", 1)) {
    take();
    expect(".");
    setting.publicScope = true;
  }
  if (eat("QUOTED_IDENTIFIER")) setting.kind = SqlAnywhereOptionKind::QuotedIdentifier;
  else if (option && eat("RESERVED_KEYWORDS")) setting.kind = SqlAnywhereOptionKind::ReservedKeywords;
  else if (option && eat("NON_KEYWORDS")) setting.kind = SqlAnywhereOptionKind::NonKeywords;
  else fail("SQL Anywhere option is unavailable in this frontend", DiagnosticCode::UnsupportedSyntax);

  if (setting.kind == SqlAnywhereOptionKind::ReservedKeywords && !setting.publicScope) {
    if (context_.options.extension == SqlExtension::SapIq && !setting.temporary) setting.publicScope = true;
    else fail("reserved_keywords is a PUBLIC option");
  }
  if (option) expect("=");
  if ((setting.kind == SqlAnywhereOptionKind::QuotedIdentifier) && !option) {
    if (!at("ON") && !at("OFF")) fail("SQL Anywhere QUOTED_IDENTIFIER expects ON or OFF");
    setting.value = asciiUpper(take().value);
  } else if (!at(";") && current().kind != TokenKind::End) {
    if (current().kind != TokenKind::String) fail("SQL Anywhere SET OPTION requires a string value");
    setting.value = take().value;
    if (setting.kind == SqlAnywhereOptionKind::QuotedIdentifier) {
      const auto value = asciiUpper(*setting.value);
      if (value != "ON" && value != "OFF") fail("SQL Anywhere QUOTED_IDENTIFIER expects ON or OFF");
    }
  }
  setting.origin.end = previous().range.end;
  return statement;
}

void SqlAnywhereParser::afterStatementParsed(const ModelStatement &statement) {
  if (!statement.ext().sqlAnywhereSetting) return;
  const auto &setting = *statement.ext().sqlAnywhereSetting;
  switch (setting.kind) {
    case SqlAnywhereOptionKind::QuotedIdentifier:
      quotedIdentifier_ = setting.value ? asciiUpper(*setting.value) == "ON"
                                        : context_.options.sqlAnywhereQuotedIdentifier;
      break;
    case SqlAnywhereOptionKind::ReservedKeywords:
      limitReserved_ = setting.value && limitKeywordIn(*setting.value);
      break;
    case SqlAnywhereOptionKind::NonKeywords:
      limitExcluded_ = setting.value && limitKeywordIn(*setting.value);
      break;
  }
}

ModelStatement SqlAnywhereParser::createVariable() {
  expect("CREATE");
  CstSpanGuard cst(*this, cst::SyntaxKind::DialectStatement, previous().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::SqlAnywhereVariable;
  auto &definition = statement.mutExt().sqlAnywhereVariable.emplace();
  definition.action = SqlAnywhereVariableAction::Create;
  definition.origin.begin = previous().range.begin;
  if (eat("OR")) {
    expect("REPLACE");
    definition.replace = true;
  }
  definition.database = eat("DATABASE");
  expect("VARIABLE");
  if (definition.database && eat("IF")) {
    expect("NOT");
    expect("EXISTS");
    definition.existenceGuard = true;
  }
  const auto rawName = qualifiedName();
  if (rawName.size() > (definition.database ? 2u : 1u))
    fail("SQL Anywhere variable name has too many components");
  if (definition.replace && (definition.existenceGuard || rawName.size() > 1))
    fail("SQL Anywhere OR REPLACE disallows an explicit owner or IF NOT EXISTS");
  definition.nameOrigin = {rawName.front().range.begin, rawName.back().range.end};
  definition.name = canon(rawName);
  definition.type = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(typeSpec());
  if (eat("=") || eat("DEFAULT")) {
    const auto value = expression();
    requireScalar(value);
    statement.arguments.push_back(value);
  }
  definition.origin.end = previous().range.end;
  return statement;
}

ModelStatement SqlAnywhereParser::variable(SqlAnywhereVariableAction action) {
  CstSpanGuard cst(*this, cst::SyntaxKind::DialectStatement, current().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::SqlAnywhereVariable;
  auto &variable = statement.mutExt().sqlAnywhereVariable.emplace();
  variable.action = action;
  variable.origin.begin = current().range.begin;
  if (action == SqlAnywhereVariableAction::Drop) {
    expect("DROP");
    variable.database = eat("DATABASE");
    expect("VARIABLE");
    if (eat("IF")) {
      expect("EXISTS");
      variable.existenceGuard = true;
    }
  } else {
    expect("SET");
  }
  const auto rawName = qualifiedName();
  if (rawName.size() > (variable.database || action == SqlAnywhereVariableAction::Assign ? 2u : 1u))
    fail("SQL Anywhere variable name has too many components");
  variable.nameOrigin = {rawName.front().range.begin, rawName.back().range.end};
  variable.name = canon(rawName);
  if (action == SqlAnywhereVariableAction::Assign) {
    expect("=");
    const auto value = expression();
    requireScalar(value);
    statement.arguments.push_back(value);
  }
  variable.origin.end = previous().range.end;
  return statement;
}

ExprId SqlAnywhereParser::specializedValue() {
  if (current().kind != TokenKind::BinaryLiteral) return 0;
  auto bytes = std::string_view(current().value).substr(2);
  if (bytes.find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos)
    fail("invalid SQL Anywhere hexadecimal literal");
  auto value = asciiUpper(bytes);
  if (value.size() % 2) value.insert(value.begin(), '0');
  const auto token = take();
  if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryLiteralExpr, token.range);
  return node(ExprKind::BinaryLiteral, token.range, std::move(value), {}, {});
}

ExprId SqlAnywhereParser::paginationValue(std::size_t nesting) {
  if (depth_ + nesting >= context_.options.limits.nesting)
    fail("SQL Anywhere pagination expression exceeds the nesting limit", DiagnosticCode::ResourceLimit);
  if (eat("(")) {
    const auto value = paginationArithmetic(0, nesting + 1);
    if (!eat(")"))
      fail("SQL Anywhere row limit requires a simple integer expression", DiagnosticCode::InvalidQueryShape);
    return value;
  }
  if (current().kind == TokenKind::Parameter) return primary();
  if (current().kind == TokenKind::Number || at("+") || at("-")) return sequenceIntegerLiteral(true);
  auto name = qualifiedName();
  if (name.size() > 2) fail("SQL Anywhere pagination accepts only an optionally owner-qualified variable");
  const auto range = SourceRange{name.front().range.begin, name.back().range.end};
  return node(ExprKind::Variable, range, {}, std::move(name), {});
}

ExprId SqlAnywhereParser::paginationArithmetic(int precedence, std::size_t nesting) {
  const auto begin = current().range.begin;
  auto left = paginationValue(nesting);
  while (true) {
    const auto next = at("+") || at("-") ? 1 : at("*") ? 2 : 0;
    if (!next || next < precedence) return left;
    auto operation = take();
    const auto right = paginationArithmetic(next + 1, nesting + 1);
    left = node(ExprKind::Binary, {begin, previous().range.end}, std::move(operation.value), {}, {left, right});
  }
}

void SqlAnywhereParser::selectPrefix(ModelStatement &query) {
  if (eat("FIRST")) {
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::LimitClause, previous().range);
    query.limitSyntax = LimitSyntax::SqlAnywhereFirst;
    query.limit = node(ExprKind::Number, previous().range, "1", {}, {});
  } else if (eat("TOP")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
    query.limitSyntax = LimitSyntax::SqlAnywhereTop;
    if (!eat("ALL")) query.limit = paginationValue();
    if (eat("START")) {
      expect("AT");
      query.mutExt().sqlAnywhereStartAt = paginationValue();
      const auto range = astExpr(query.ext().sqlAnywhereStartAt).origin;
      const auto one = node(ExprKind::Number, {range.end, range.end}, "1", {}, {});
      query.offset = node(ExprKind::Binary, range, "-", {}, {query.ext().sqlAnywhereStartAt, one});
    }
  }
}

void SqlAnywhereParser::cursorMode(ModelStatement &statement) {
  if (!eat("FOR")) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::RowLockClause, previous().range.begin);
  auto &cursor = statement.mutExt().sqlAnywhereCursor.emplace();
  cursor.origin.begin = previous().range.begin;
  if (eat("READ")) {
    expect("ONLY");
    cursor.mode = SqlAnywhereCursorMode::ReadOnly;
  } else {
    expect("UPDATE");
    cursor.mode = SqlAnywhereCursorMode::Update;
    if (eat("BY")) {
      if (eat("LOCK")) cursor.mode = SqlAnywhereCursorMode::Lock;
      else if (eat("VALUES")) cursor.mode = SqlAnywhereCursorMode::Values;
      else if (eat("TIMESTAMP")) cursor.mode = SqlAnywhereCursorMode::Timestamp;
      else fail("SQL Anywhere FOR UPDATE BY expects LOCK, VALUES or TIMESTAMP");
    } else if (eat("OF")) {
      cursor.mode = SqlAnywhereCursorMode::Columns;
      if (eat("(")) {
        do {
          if (cursor.columns.size() >= context_.options.limits.columnsPerQuery)
            fail("SQL Anywhere cursor column count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
          cursor.columns.push_back(canon(namePart()));
        } while (eat(","));
        expect(")");
      }
    }
  }
  cursor.origin.end = previous().range.end;
}

void SqlAnywhereParser::queryTail(ModelStatement &query) {
  cursorMode(query);
  if (!at("LIMIT")) return;
  if (!limitReserved_ || limitExcluded_)
    fail("SQL Anywhere LIMIT is disabled in reserved_keywords for this session", DiagnosticCode::UnsupportedSyntax);
  if (query.limitSyntax != LimitSyntax::None) fail("SQL Anywhere allows only one row limit per query block");
  expect("LIMIT");
  CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
  query.limitSyntax = LimitSyntax::LimitOffset;
  query.limit = paginationValue();
  if (eat(",")) {
    query.limitSyntax = LimitSyntax::CommaLimit;
    query.offset = query.limit;
    query.limit = paginationValue();
  } else if (eat("OFFSET")) {
    query.offset = paginationValue();
  }
}

void SqlAnywhereParser::dmlTop(ModelStatement &statement) {
  if (statement.kind == StatementKind::Update || statement.kind == StatementKind::Delete)
    selectPrefix(statement);
}

void SqlAnywhereParser::writeStatementTail(ModelStatement &statement) {
  if (statement.kind == StatementKind::Update || statement.kind == StatementKind::Delete) orderBy(statement);
}

bool SqlAnywhereParser::allowsCreateOrReplace(ObjectKind object) const {
  return object == ObjectKind::Table || object == ObjectKind::View;
}

void SqlAnywhereParser::tableStorePrefix(ModelDdl &ddl) {
  if (ddl.globalTemporary) {
    ddl.sqlAnywhereTemporaryTable = SqlAnywhereTemporaryTable{
        SqlAnywhereTemporaryScope::Global, {}, false, previous().range};
  } else if (eat("LOCAL")) {
    const auto begin = previous().range.begin;
    expect("TEMPORARY");
    ddl.temporary = true;
    ddl.sqlAnywhereTemporaryTable = SqlAnywhereTemporaryTable{
        SqlAnywhereTemporaryScope::Local, {}, false, {begin, previous().range.end}};
  }
}

bool SqlAnywhereParser::createDialectDdl(ModelStatement &, ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  const auto &last = ddl.name.back();
  const auto raw = context_.source.slice(ddl.nameOrigin);
  const bool quoted = !raw.empty() && (raw.back() == '"' || raw.back() == ']' || raw.back() == '`');
  if (!ddl.temporary && !quoted && !last.empty() && last.front() == '#') {
    ddl.temporary = true;
    ddl.sqlAnywhereTemporaryTable = SqlAnywhereTemporaryTable{SqlAnywhereTemporaryScope::HashLocal, {}, false, ddl.nameOrigin};
  }
  if (!eat("LIKE")) return false;
  ddl.likeTable = canon(referencedName(NameCompletionKind::Table));
  tableOptions(ddl);
  return true;
}

bool SqlAnywhereParser::customTableOption(ModelDdl &ddl) {
  const bool commit = at("ON") && at("COMMIT", 1);
  const bool nonTransactional = at("NOT") && at("TRANSACTIONAL", 1);
  const bool shared = at("SHARE") && at("BY", 1);
  if (!commit && !nonTransactional && !shared) return false;
  if (!ddl.sqlAnywhereTemporaryTable) fail("SQL Anywhere temporary table options require a temporary table");
  CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  auto &temporary = *ddl.sqlAnywhereTemporaryTable;
  if (shared) {
    expect("SHARE");
    expect("BY");
    expect("ALL");
    if (temporary.shared) fail("duplicate SQL Anywhere SHARE BY ALL");
    temporary.shared = true;
  } else {
    if (temporary.writtenCommit || temporary.shared) fail("duplicate or misplaced SQL Anywhere temporary table commit policy");
    if (nonTransactional) {
      expect("NOT");
      expect("TRANSACTIONAL");
      temporary.writtenCommit = SqlAnywhereCommitRows::NonTransactional;
    } else {
      expect("ON");
      expect("COMMIT");
      if (eat("DELETE")) temporary.writtenCommit = SqlAnywhereCommitRows::Delete;
      else {
        expect("PRESERVE");
        temporary.writtenCommit = SqlAnywhereCommitRows::Preserve;
      }
      expect("ROWS");
      ddl.onCommit = temporary.writtenCommit == SqlAnywhereCommitRows::Delete ? "DELETE ROWS" : "PRESERVE ROWS";
    }
  }
  temporary.origin.end = previous().range.end;
  return true;
}

void SqlAnywhereParser::createTableQueryTail(ModelDdl &ddl) {
  if (eat("WITH")) {
    if (ddl.temporary) fail("SQL Anywhere WITH DATA applies to persistent tables");
    ddl.withNoData = eat("NO");
    expect("DATA");
  }
  tableOptions(ddl);
}

bool SqlAnywhereParser::customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> &column) {
  const auto begin = current().range.begin;
  const bool compute = at("COMPUTE");
  const bool identity = at("IDENTITY");
  const bool global = at("DEFAULT") && at("GLOBAL", 1) && at("AUTOINCREMENT", 2);
  const bool automatic = at("DEFAULT") && at("AUTOINCREMENT", 1);
  if (!compute && !identity && !global && !automatic) return false;
  if (column.generated || column.identity != IdentityKind::None || column.defaultValue)
    fail("SQL Anywhere column already has a default or generated value");
  CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, begin);
  if (compute) {
    expect("COMPUTE");
    expect("(");
    column.generated = expression();
    requireScalar(column.generated);
    expect(")");
    column.stored = true;
    return true;
  }
  auto &numbering = column.sqlAnywhereNumbering.emplace();
  if (identity) {
    expect("IDENTITY");
    column.identity = IdentityKind::Identity;
    numbering.mode = SqlAnywhereNumberingMode::Identity;
  } else {
    expect("DEFAULT");
    if (global) expect("GLOBAL");
    expect("AUTOINCREMENT");
    column.identity = IdentityKind::AutoIncrement;
    numbering.mode = global ? SqlAnywhereNumberingMode::GlobalAutoIncrement : SqlAnywhereNumberingMode::AutoIncrement;
    if (global && eat("(")) {
      numbering.partitionSize = ddlUnsignedInteger();
      expect(")");
    }
  }
  numbering.origin = {begin, previous().range.end};
  return true;
}

void SqlAnywhereParser::validateDialectStatement(const ModelStatement &statement) {
  if (!statement.ddl || statement.kind != StatementKind::Create) return;
  const auto &ddl = *statement.ddl;
  if (ddl.temporary && !ddl.sqlAnywhereTemporaryTable)
    fail("SQL Anywhere temporary table syntax requires GLOBAL or LOCAL");
  if (!ddl.sqlAnywhereTemporaryTable) return;
  const auto &temporary = *ddl.sqlAnywhereTemporaryTable;
  if (temporary.local() && (ddl.name.size() != 1 || ddl.orReplace))
    fail("SQL Anywhere local temporary tables cannot declare an owner or use OR REPLACE");
  if (temporary.shared && (temporary.local() || temporary.commitRows() == SqlAnywhereCommitRows::Delete))
    fail("SQL Anywhere SHARE BY ALL requires a global temporary table with PRESERVE ROWS or NOT TRANSACTIONAL",
         DiagnosticCode::InvalidQueryShape);
}

} // namespace quesail::sql::compiler
