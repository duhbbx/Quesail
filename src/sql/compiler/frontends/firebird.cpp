#include "frontends_mysql.hpp"
#include "frontends_oracle.hpp"
#include "frontends_embedded.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/ext/firebird_context.hpp"
#include "../dialects/ext/firebird_session.hpp"
#include "../dialects/ext/firebird_temporal.hpp"
#include "../parser/sql_literal.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <charconv>

namespace quesail::sql::compiler {

std::shared_ptr<const FirebirdLiteralCharset> FirebirdParser::literalCharset() {
  if (current().kind != TokenKind::Word || current().value.empty() || current().value.front() != '_' ||
      !validFirebirdCharsetName(std::string_view(current().value).substr(1)) || cursor_ + 1 >= tokens_.size())
    return {};
  const auto next = tokens_[cursor_ + 1].kind;
  if (next != TokenKind::String && next != TokenKind::BinaryLiteral) return {};
  auto token = take();
  return std::make_shared<const FirebirdLiteralCharset>(
      FirebirdLiteralCharset{asciiUpper(std::string_view(token.value).substr(1)), token.range});
}

bool FirebirdParser::sessionStatementAhead() const {
  return (at("SET") && (at("DECFLOAT", 1) || at("TIME", 1))) ||
         (at("ALTER") && at("SESSION", 1));
}

ModelStatement FirebirdParser::sessionStatement() {
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::FirebirdSessionStatement, current().range.begin);
  if (featureStatus(context_.dialect, context_.options, SqlFeature::FirebirdSessionManagement) != FeatureStatus::Available)
    fail("Firebird session management requires Firebird 4 or later", DiagnosticCode::UnsupportedVersion);
  ModelStatement statement;
  statement.kind = StatementKind::FirebirdSession;
  auto &setting = statement.mutExt().firebirdSession.emplace();
  setting.origin.begin = current().range.begin;
  if (eat("ALTER")) {
    expect("SESSION");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"RESET"};
    expect("RESET");
  } else if (at("TIME", 1)) {
    expect("SET");
    expect("TIME");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"ZONE"};
    expect("ZONE");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"LOCAL", "'UTC'"};
    auto &zone = setting.action.emplace<FirebirdTimeZoneSetting>();
    zone.origin = current().range;
    if (!eat("LOCAL")) {
      zone.charset = literalCharset();
      if (current().kind != TokenKind::String && current().kind != TokenKind::BinaryLiteral)
        fail("Firebird SET TIME ZONE expects LOCAL or a zone string");
      auto literal = take();
      zone.origin.end = literal.range.end;
      zone.binary = literal.kind == TokenKind::BinaryLiteral;
      zone.zone = zone.binary ? decodeHexOctets(literal.value) : std::optional{std::move(literal.value)};
      if (!zone.zone) fail("invalid hexadecimal Firebird time zone");
      if (const auto error = firebirdTimeZoneError(*zone.zone); !error.empty()) {
        context_.report(DiagnosticCode::InvalidQueryShape, zone.origin, std::string(error));
        throw ParseFailure{};
      }
    }
  } else {
    expect("SET");
    expect("DECFLOAT");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"ROUND", "TRAPS TO"};
    if (eat("ROUND")) {
      if (completionNameAhead())
        nameCompletionProbe_->keywords.assign(firebirdDecFloatRoundingNames.begin(), firebirdDecFloatRoundingNames.end());
      const auto word = asciiUpper(current().value);
      const auto next = std::find(firebirdDecFloatRoundingNames.begin(), firebirdDecFloatRoundingNames.end(), word);
      if (current().kind != TokenKind::Word || next == firebirdDecFloatRoundingNames.end())
        fail("expected a Firebird DECFLOAT rounding mode");
      setting.action = static_cast<FirebirdDecFloatRounding>(next - firebirdDecFloatRoundingNames.begin());
      take();
    } else {
      expect("TRAPS");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
      expect("TO");
      auto &traps = setting.action.emplace<FirebirdDecFloatTraps>();
      if (completionNameAhead())
        nameCompletionProbe_->keywords.assign(firebirdDecFloatTrapNames.begin(), firebirdDecFloatTrapNames.end());
      if (current().kind != TokenKind::End && !at(";")) {
        do {
          if (completionNameAhead()) {
            nameCompletionProbe_->keywords.clear();
            for (std::size_t i = 0; i < firebirdDecFloatTrapNames.size(); ++i)
              if (!(traps.mask & firebirdDecFloatTrapBit(i)))
                nameCompletionProbe_->keywords.emplace_back(firebirdDecFloatTrapNames[i]);
          }
          const auto word = asciiUpper(current().value);
          const auto next = std::find(firebirdDecFloatTrapNames.begin(), firebirdDecFloatTrapNames.end(), word);
          if (current().kind != TokenKind::Word || next == firebirdDecFloatTrapNames.end())
            fail("expected a Firebird DECFLOAT trap name");
          traps.mask |= firebirdDecFloatTrapBit(static_cast<std::size_t>(next - firebirdDecFloatTrapNames.begin()));
          take();
        } while (eat(","));
      }
    }
  }
  setting.origin.end = previous().range.end;
  return statement;
}

void FirebirdParser::applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() != 1 || type.isQuoted(0) ||
      featureStatus(context_.dialect, context_.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available)
    return;
  const auto name = asciiUpper(type.name.front());
  const auto unavailable = [&](std::string message) {
    context_.report(DiagnosticCode::UnsupportedVersion, type.origin, std::move(message));
    throw ParseFailure{};
  };
  if (name == "FLOAT" && !type.arguments.empty()) {
    type.firebirdLegacyFloatPrecision = true;
    return;
  }
  if (name == "INT128" || name == "DECFLOAT") {
    unavailable(name + " requires Firebird 4 or later");
    return;
  }
  if (name == "TIME" || name == "TIMESTAMP") {
    if (!type.modifiers.empty()) unavailable("explicit time zone type modifiers require Firebird 4 or later");
    return;
  }
  if ((name == "DECIMAL" || name == "NUMERIC" || name == "DEC") && !type.arguments.empty()) {
    auto value = std::string_view(type.arguments.front().value);
    if (!value.empty() && value.front() == '+') value.remove_prefix(1);
    int precision = 0;
    const auto *end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, precision);
    if (type.arguments.front().kind == TokenKind::Number && parsed.ec == std::errc{} && parsed.ptr == end &&
        precision > 18 && precision <= 38)
      unavailable("precision above 18 requires Firebird 4 or later");
  }
}

bool FirebirdParser::dialectRowSourceAhead() const {
  if (!nameToken()) return false;
  std::size_t end = 1;
  while (at(".", end) && cursor_ + end + 1 < tokens_.size()) {
    const auto &part = tokens_[cursor_ + end + 1];
    if (part.kind != TokenKind::Word && part.kind != TokenKind::Identifier) break;
    end += 2;
  }
  return at("(", end);
}

ModelTable FirebirdParser::dialectRowSource() {
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::FirebirdProcedureSourceClause, current().range.begin);
  ModelTable source;
  auto &procedure = source.firebirdProcedure.emplace();
  procedure.origin.begin = current().range.begin;
  setTableName(source, context_.dialect, referencedName(NameCompletionKind::RowFunction));
  if (source.name.size() > 2) fail("Firebird FROM procedure uses procedure or package.procedure");
  expect("(");
  do {
    if (procedure.arguments.size() >= context_.options.limits.columnsPerQuery)
      fail("Firebird procedure argument count exceeds the list limit", DiagnosticCode::ResourceLimit);
    const auto argument = expression();
    requireScalar(argument);
    procedure.arguments.push_back(argument);
  } while (eat(","));
  expect(")");
  procedure.origin.end = previous().range.end;
  if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  source.sourceRange = {procedure.origin.begin, previous().range.end};
  return source;
}

ExprId FirebirdParser::specializedValue() {
  if (at("NEXT") && at("VALUE", 1) && at("FOR", 2)) {
    const auto begin = take().range.begin;
    take(); take(); // VALUE FOR
    auto sequence = referencedName(NameCompletionKind::Sequence);
    if (sequence.size() > 1) fail("Firebird sequence references are unqualified");
    return node(ExprKind::SequenceValue, {begin, previous().range.end}, "NEXT VALUE FOR", std::move(sequence), {});
  }
  if (current().kind == TokenKind::Word && at("(", 1)) {
    const auto fn = asciiUpper(current().value);
    if (fn == "DATEADD") {
      const auto begin = take().range.begin;
      expect("(");
      if (current().kind == TokenKind::Word && at(",", 1)) {
        const auto unit = take();
        expect(",");
        const auto amount = expression();
        expect(",");
        const auto target = expression();
        expect(")");
        return node(ExprKind::Call, {begin, previous().range.end}, "KEYWORD",
                     {{"DATEADD", false, {begin, begin + 7}},
                      {asciiUpper(unit.value), false, unit.range}},
                     {amount, target});
      }
      const auto amount = expression();
      if (current().kind != TokenKind::Word) fail("DATEADD expects a temporal unit");
      const auto unit = take();
      expect("TO");
      const auto target = expression();
      expect(")");
      return node(ExprKind::Call, {begin, previous().range.end}, "KEYWORD",
                   {{"DATEADD", false, {begin, begin + 7}},
                    {asciiUpper(unit.value), false, unit.range}},
                   {amount, target});
    }
    if (fn == "CRYPT_HASH" || fn == "HASH") {
      const auto begin = take().range.begin;
      expect("(");
      const auto input = expression();
      std::vector<ExprId> args{input};
      if (eat("USING")) {
        args.push_back(expression());
      } else if (eat(",")) {
        args.push_back(expression());
      }
      expect(")");
      return node(ExprKind::Call, {begin, previous().range.end}, "KEYWORD",
                   {{fn, false, {begin, begin + fn.size()}}}, std::move(args));
    }
    if (fn == "MOD" || fn == "MAXVALUE" || fn == "MINVALUE") {
      const auto begin = take().range.begin;
      expect("(");
      std::vector<ExprId> args;
      do {
        args.push_back(expression());
      } while (eat(","));
      expect(")");
      return node(ExprKind::Call, {begin, previous().range.end}, "KEYWORD",
                   {{fn, false, {begin, begin + fn.size()}}}, std::move(args));
    }
    if (fn == "OVERLAY") {
      const auto begin = take().range.begin;
      expect("(");
      const auto base = expression();
      expect("PLACING");
      const auto placing = expression();
      expect("FROM");
      const auto start = expression();
      std::vector<ExprId> args{base, placing, start};
      if (eat("FOR")) args.push_back(expression());
      expect(")");
      return node(ExprKind::Call, {begin, previous().range.end}, "KEYWORD",
                   {{"OVERLAY", false, {begin, begin + 7}}}, std::move(args));
    }
    if (fn == "DATEDIFF") {
      const auto begin = take().range.begin;
      expect("(");
      if (current().kind != TokenKind::Word) fail("DATEDIFF expects a temporal unit");
      const auto unit = take();
      ExprId first = 0, second = 0;
      if (eat("FROM")) {
        first = expression();
        expect("TO");
        second = expression();
      } else {
        expect(",");
        first = expression();
        expect(",");
        second = expression();
      }
      expect(")");
      return node(ExprKind::Call, {begin, previous().range.end}, "KEYWORD",
                   {{"DATEDIFF", false, {begin, begin + 8}},
                    {asciiUpper(unit.value), false, unit.range}},
                   {first, second});
    }
  }
  if (auto charset = literalCharset()) {
    auto token = take();
    const auto kind = token.kind == TokenKind::BinaryLiteral ? ExprKind::BinaryLiteral : ExprKind::String;
    if (cstRecorder_ && token.range.end > charset->origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::FirebirdLiteralCharsetExpr, {charset->origin.begin, token.range.end});
    auto literal = makeExpr(kind, {charset->origin.begin, token.range.end}, std::move(token.value), {}, {});
    literal.dialectMut().firebirdLiteralCharset = std::move(charset);
    return node(std::move(literal));
  }
  if (current().kind != TokenKind::Word || at(".", 1)) return 0;
  const auto spelling = asciiUpper(current().value);
  if (spelling == "RDB$ERROR" && at("(", 1)) {
    if (!context_.names.firebirdPsql)
      fail("RDB$ERROR is only available in Firebird PSQL", DiagnosticCode::UnsupportedSyntax);
    const auto function = take();
    expect("(");
    if (completionNameAhead())
      nameCompletionProbe_->keywords = {"GDSCODE", "SQLCODE", "SQLSTATE", "EXCEPTION", "MESSAGE"};
    const auto field = firebirdErrorField(asciiUpper(current().value));
    if (!field || current().kind != TokenKind::Word)
      fail("expected a Firebird RDB$ERROR context field");
    const auto fieldToken = take();
    expect(")");
    return node(ExprKind::Call, {function.range.begin, previous().range.end}, "KEYWORD",
                 {{spelling, false, function.range},
                  {std::string(field->name), false, fieldToken.range}}, {});
  }
  if (at("(", 1)) return 0;
  const auto *value = firebirdContextVariable(spelling);
  if (!value || (value->psqlOnly && !context_.names.firebirdPsql) ||
      (value->relationTriggerOnly && !context_.names.firebirdDmlTrigger)) return 0;
  const auto token = take();
  return node(ExprKind::Call, token.range, "KEYWORD",
               {{spelling, false, token.range}}, {});
}

ExprId FirebirdParser::postfix(ExprId base) {
  if (!at("[")) return base;
  const auto &source = astExpr(base);
  if (source.kind != ExprKind::Name || previous().value == ")")
    fail("Firebird subscripting requires an array column or variable", DiagnosticCode::InvalidQueryShape);
  take();
  const auto begin = source.origin.begin;
  std::vector<ExprId> operands{base};
  do {
    if (operands.size() == 17)
      fail("Firebird arrays support at most 16 subscripts", DiagnosticCode::InvalidQueryShape);
    const auto index = expression();
    requireScalar(index);
    operands.push_back(index);
  } while (eat(","));
  expect("]");
  auto axes = std::string(operands.size() - 1, static_cast<char>(SubscriptKind::Index));
  return node(ExprKind::Subscript, {begin, previous().range.end}, std::move(axes), {}, std::move(operands));
}

ModelStatement FirebirdParser::callStatement() {
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::CallStatement, current().range.begin);
  if (at("CALL")) fail("Firebird uses EXECUTE PROCEDURE", DiagnosticCode::UnsupportedSyntax);
  ModelStatement invocation;
  invocation.kind = StatementKind::Call;
  expect("EXECUTE");
  expect("PROCEDURE");
  const auto rawRoutine = referencedName(NameCompletionKind::Procedure);
  invocation.routine = canon(rawRoutine);
  if (invocation.routine.size() > 2)
    fail("Firebird procedure references use procedure or package.procedure", DiagnosticCode::InvalidQueryShape);
  const bool grouped = eat("(");
  if (grouped || (current().kind != TokenKind::End && !at(";"))) {
    std::unordered_set<std::string> named;
    do {
      const auto value = callArgument(rawRoutine, invocation.arguments.size(), named, true);
      requireScalar(value);
      invocation.arguments.push_back(value);
    } while (eat(","));
  }
  if (grouped) expect(")");
  return invocation;
}

Parser::DmlGrammar FirebirdParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.returning = true;
  grammar.multiValues = false;
  grammar.leadingWith = false;
  grammar.qualifiedAssignment = true;
  return grammar;
}

bool FirebirdParser::nameToken() const {
  return at("FIRST") || at("SKIP") || Parser::nameToken();
}

ExprId FirebirdParser::firstSkipValue() {
  if (!eat("(")) return Parser::limitValue();
  const auto value = expression();
  requireScalar(value);
  expect(")");
  return value;
}

bool FirebirdParser::firstSkipBoundAhead() const {
  const auto kind = tokens_.at(cursor_ + 1).kind;
  return at("(", 1) || kind == TokenKind::Number || kind == TokenKind::Parameter;
}

void FirebirdParser::selectBeforeQuantifier(ModelStatement &query) {
  const auto cstBegin = current().range.begin;
  if (completionNameAhead()) nameCompletionProbe_->expressionKeywords = {"FIRST", "SKIP", "DISTINCT"};
  if (at("FIRST") && firstSkipBoundAhead()) {
    take();
    query.limit = firstSkipValue();
  }
  if (completionNameAhead() && query.limit) nameCompletionProbe_->expressionKeywords = {"SKIP", "DISTINCT"};
  if (at("SKIP") && firstSkipBoundAhead()) {
    take();
    query.offset = firstSkipValue();
  }
  if (query.limit || query.offset) {
    query.limitSyntax = LimitSyntax::FirebirdFirstSkip;
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::LimitClause, {cstBegin, previous().range.end});
  }
}

void FirebirdParser::selectPrefix(ModelStatement &query) {
  // FIRST and SKIP can also be ordinary column names. Parentheses may
  // introduce a call when the row-limit position has already passed.
  if ((at("FIRST") || at("SKIP")) && !at("(", 1) && firstSkipBoundAhead() &&
      (query.distinct || query.limitSyntax == LimitSyntax::FirebirdFirstSkip))
    fail("FIRST and SKIP must precede the Firebird SELECT quantifier");
}

void FirebirdParser::rowsClause(ModelStatement &statement) {
  if (!eat("ROWS")) return;
  const auto begin = previous().range.begin;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::LimitClause, begin);
  const auto first = expression();
  requireScalar(first);
  statement.limitSyntax = LimitSyntax::FirebirdRows;
  if (!eat("TO")) {
    statement.limit = first;
    return;
  }
  const auto last = expression();
  requireScalar(last);
  statement.rowNumberRange = RowNumberRange{first, last, {begin, previous().range.end}};
}

void FirebirdParser::pagination(ModelStatement &query) {
  if (at("LIMIT")) fail("Firebird pagination uses FIRST/SKIP, ROWS or OFFSET/FETCH");
  if (query.limitSyntax != LimitSyntax::None && (at("ROWS") || at("OFFSET") || at("FETCH")))
    fail("FIRST/SKIP cannot be combined with ROWS or OFFSET/FETCH");
  rowsClause(query);
  if (query.limitSyntax == LimitSyntax::FirebirdRows) {
    if (at("OFFSET") || at("FETCH")) fail("ROWS cannot be combined with OFFSET/FETCH");
    return;
  }
  offsetFetch(query, false);
  if (query.limitWithTies) fail("Firebird FETCH only supports ROWS ONLY");
}

void FirebirdParser::queryTail(ModelStatement &query) {
  pagination(query);
  const auto start = current().range.begin;
  bool seenForUpdate = false;
  ModelRowLock lock;
  lock.strength = RowLockStrength::Update;
  if (at("FOR") && at("UPDATE", 1)) {
    seenForUpdate = true;
    take(); // FOR
    take(); // UPDATE
    if (eat("OF")) {
      do {
        auto name = qualifiedName();
        if (name.size() > 2) fail("Firebird FOR UPDATE OF allows at most one qualifier");
        lock.targets.push_back(canon(name));
      } while (eat(","));
    }
  }
  if (at("WITH") && at("LOCK", 1)) {
    take(); // WITH
    take(); // LOCK
    if (eat("SKIP")) {
      expect("LOCKED");
      if (featureStatus(context_.dialect, context_.options, SqlFeature::FirebirdSkipLocked) !=
          FeatureStatus::Available)
        fail("SKIP LOCKED requires Firebird 5 or later", DiagnosticCode::UnsupportedVersion);
      lock.wait = RowLockWait::SkipLocked;
    }
    lock.origin = {start, previous().range.end};
    if (cstRecorder_ && lock.origin.end > lock.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::RowLockClause, lock.origin);
    query.rowLocks.push_back(std::move(lock));
  } else if (seenForUpdate) {
    lock.origin = {start, previous().range.end};
    if (cstRecorder_ && lock.origin.end > lock.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::RowLockClause, lock.origin);
    query.rowLocks.push_back(std::move(lock));
  }
}

void FirebirdParser::beforeWriteReturning(ModelStatement &statement) {
  orderBy(statement);
  rowsClause(statement);
}

ModelStatement FirebirdParser::update() {
  if (!at("OR", 1)) return Parser::defaultUpdate();
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectDmlStatement, current().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::Insert;
  auto &upsert = statement.mutExt().firebirdUpsert.emplace();
  upsert.origin.begin = current().range.begin;
  expect("UPDATE");
  expect("OR");
  expect("INSERT");
  expect("INTO");
  auto &target = statement.target.emplace();
  target.sourceRange.begin = current().range.begin;
  setTableName(target, context_.dialect, referencedName(NameCompletionKind::Relation));
  if (target.name.size() != 1) fail("Firebird UPDATE OR INSERT expects a local table or view");
  target.sourceRange.end = previous().range.end;
  if (at("(")) columnList(statement.columns);
  statement.identityOverride = identityOverrideClause();
  expect("VALUES");
  writeValues(statement, false, false);
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"MATCHING", "ORDER BY", "ROWS", "RETURNING"};
  if (eat("MATCHING")) {
    upsert.matchingOrigin.begin = previous().range.begin;
    expect("(");
    do {
      if (upsert.matching.size() >= context_.options.limits.columnsPerQuery)
        fail("Firebird MATCHING column limit exceeded", DiagnosticCode::ResourceLimit);
      noteTableColumn(target);
      const auto col = namePart();
      upsert.matching.push_back(canon(col));
      upsert.matchingOrigins.push_back(col.range);
    } while (eat(","));
    expect(")");
    upsert.matchingOrigin.end = previous().range.end;
  }
  Parser::beforeWriteReturning(statement);
  returning(statement);
  upsert.origin.end = previous().range.end;
  return statement;
}

std::pair<std::string, int> FirebirdParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 100};
  return Parser::binaryOperator();
}

ExprId FirebirdParser::dialectPredicate(ExprId left, int minimum) {
  const int power = precedence("LIKE");
  if (minimum > power) return 0;
  const bool neg = at("NOT");
  const std::size_t off = neg ? 1 : 0;
  std::string op;
  if (at("STARTING", off)) {
    const auto begin = astExpr(left).origin.begin;
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, begin);
    if (neg) take();
    take();
    eat("WITH");
    const auto right = expression(power + 1);
    op = neg ? "NOT STARTING WITH" : "STARTING WITH";
    return node(ExprKind::Binary, {begin, previous().range.end}, std::move(op), {}, {left, right});
  }
  if (at("CONTAINING", off)) {
    const auto begin = astExpr(left).origin.begin;
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, begin);
    if (neg) take();
    take();
    const auto right = expression(power + 1);
    op = neg ? "NOT CONTAINING" : "CONTAINING";
    return node(ExprKind::Binary, {begin, previous().range.end}, std::move(op), {}, {left, right});
  }
  if (at("SIMILAR", off) && at("TO", off + 1)) {
    const auto begin = astExpr(left).origin.begin;
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, begin);
    if (neg) take();
    take(); take(); // SIMILAR TO
    const auto right = expression(power + 1);
    op = neg ? "NOT SIMILAR TO" : "SIMILAR TO";
    if (eat("ESCAPE")) {
      const auto esc = expression(power + 1);
      return node(ExprKind::LikeEscape, {begin, previous().range.end}, std::move(op), {}, {left, right, esc});
    }
    return node(ExprKind::Binary, {begin, previous().range.end}, std::move(op), {}, {left, right});
  }
  return 0;
}

} // namespace quesail::sql::compiler
