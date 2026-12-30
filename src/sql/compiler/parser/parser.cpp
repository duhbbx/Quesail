#include "quesail/sql/compiler/extremum.hpp"
#include "date_function.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/dialect_keyword_table.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/pratt_precedence.hpp"
#include "quesail/sql/cst/event_builder.hpp"
#include "local_scope.hpp"
#include "parser.hpp"
#include "frontends/postgres_corpus_extensions.hpp"
#include "stack_budget.hpp"
#include "sql_literal.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <charconv>
#include <limits>
#include <set>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler {
namespace {
bool reserved(std::string_view value) {
  return isCoreReservedKeyword(asciiUpper(value));
}
bool timeOrSessionValue(Dialect dialect, const std::string &word, bool oracle, bool followedByDot) {
  if (dialectParserTraits(dialect).treatsLocalTimeAsIdentInSqlServer && (word == "LOCALTIME" || word == "LOCALTIMESTAMP"))
    return false;
  return word == "CURRENT_TIMESTAMP" || word == "CURRENT_DATE" || word == "CURRENT_TIME" ||
         word == "CURRENT_USER" || word == "SESSION_USER" || word == "SYSTEM_USER" ||
         word == "LOCALTIME" || word == "LOCALTIMESTAMP" ||
         (oracle && (word == "SYSDATE" || word == "SYSTIMESTAMP" ||
                     (!followedByDot && (word == "SESSIONTIMEZONE" || word == "DBTIMEZONE"))));
}
struct DepthGuard {
  std::size_t &depth;
  explicit DepthGuard(std::size_t &d) : depth(d) { ++depth; }
  ~DepthGuard() { --depth; }
};
cst::SyntaxKind exprSyntaxKind(ExprKind k) noexcept {
  using E = ExprKind; using S = cst::SyntaxKind;
  switch (k) {
  case E::Name: return S::NameExpr; case E::Number: return S::NumberLiteral; case E::String: return S::StringLiteral;
  case E::Null: return S::NullLiteral; case E::Boolean: return S::BooleanLiteral; case E::Parameter: return S::ParameterExpr;
  case E::Star: return S::StarExpr; case E::BinaryLiteral: return S::BinaryLiteralExpr; case E::Default: return S::DefaultExpr;
  case E::Variable: return S::VariableExpr; case E::Between: return S::BetweenExpr; case E::In: return S::InExpr;
  case E::IsNull: return S::IsNullExpr; case E::Exists: return S::ExistsExpr; case E::Row: return S::RowExpr;
  case E::Quantified: return S::QuantifiedExpr; case E::TypedLiteral: return S::TypedLiteralExpr; case E::Interval: return S::IntervalExpr;
  case E::Extract: return S::ExtractExpr; case E::TruthTest: return S::TruthTestExpr; case E::ArrayConstructor: return S::ArrayConstructorExpr;
  case E::Subscript: return S::SubscriptExpr; case E::LikeEscape: return S::LikeEscapeExpr; case E::Convert: return S::ConvertExpr;
  case E::Collate: return S::CollateExpr; case E::SqlTrim: return S::SqlTrimExpr; case E::AtTimeZone: return S::AtTimeZoneExpr;
  case E::SequenceValue: return S::SequenceValueExpr; case E::NamedArgument: return S::NamedArgumentExpr; case E::OutputArgument: return S::OutputArgumentExpr;
  case E::DatePart: return S::DatePartExpr; case E::TypeAnnotation: return S::TypeAnnotationExpr;
  default: return S::Count_;
  }
}
} // namespace
bool needsIdentifierDelimiter(Dialect dialect, const std::string &upper) {
  const auto &spec = dialectSpecFor(dialect);
  if (spec.isFamily(DialectFamily::Postgres)) {
    return keywordNeedsDelimiterInDialect(dialect, upper);
  }
  if (!spec.isFamily(DialectFamily::MySql) && !spec.isFamily(DialectFamily::SqlServer) &&
      !spec.isFamily(DialectFamily::Oracle) && !spec.isFamily(DialectFamily::Sqlite)) {
    // Other frontends have their own contextual identifier rules.
    return false;
  }
  return keywordNeedsDelimiterInDialect(dialect, upper) ||
         timeOrSessionValue(dialect, upper, spec.isFamily(DialectFamily::Oracle), false);
}
void Parser::checkCaseDepth() const {
  const std::size_t limit = dialectSpecFor(context_.dialect).maxCaseNestingDepth;
  if (limit > 0 && context_.options.extension == SqlExtension::None && caseDepth_ >= limit)
    fail("SQL Server allows up to 10 nested CASE or IIF expressions", DiagnosticCode::ResourceLimit);
}

Parser::Parser(Compilation &c) : context_(c) {
  for (const auto &token : c.tokens)
    if (token.kind != TokenKind::Comment)
      tokens_.push_back(token);
  tokenIndex_.build(tokens_);
  if (c.options.expectedTokensCursor.has_value() && !tokens_.empty()) {
    const std::size_t target = *c.options.expectedTokensCursor;
    c.expectedTokens.cursorOffset = target;
    recordingExpected_ = true;
    expectedTokenIndex_ = tokens_.size() - 1;
    for (std::size_t i = 0; i < tokens_.size(); ++i) {
      if (tokens_[i].kind == TokenKind::End ||
          (tokens_[i].range.begin <= target && target <= tokens_[i].range.end) ||
          tokens_[i].range.begin >= target) {
        expectedTokenIndex_ = i;
        break;
      }
    }
  }
}
void Parser::setTypeTokenStream(const std::vector<Token> &tokens) {
  if(tokens.empty() || tokens.back().kind!=TokenKind::End || tokens.size()-1>context_.options.limits.tokens)
    throw std::invalid_argument("invalid type token stream");
  tokens_.clear();for(const auto &token:tokens)if(token.kind!=TokenKind::Comment)tokens_.push_back(token);
  tokenIndex_.build(tokens_);
  speculativeFork_.clear();
  mysqlClosingParens_.clear();
  lookaheadMemo_.clear();
  cursor_=0;
}
void Parser::seek(std::size_t byteOffset) {
  checkStop(context_);
  cursor_=std::size_t(std::lower_bound(tokens_.begin(),tokens_.end(),byteOffset,
    [](const Token &token,std::size_t offset){return token.range.begin<offset;})-tokens_.begin());
  if(cursor_>=tokens_.size())cursor_=tokens_.size()-1;
}
void Parser::advanceCursorTo(std::size_t nextCursor) noexcept {
  cursor_ = tokens_.empty() ? 0 : std::min(nextCursor, tokens_.size() - 1);
}
BasicTypeSpec<std::vector<std::string>> Parser::parseTypeAt(std::size_t byteOffset) {
  seek(byteOffset);
  return typeSpec();
}
std::pair<ModelTrigger, std::size_t> Parser::parseMySqlTriggerHeaderAt(std::size_t byteOffset) {
  seek(byteOffset);
  auto trigger = mySqlTriggerHeader(false);
  return {std::move(trigger), current().range.begin};
}
const Token &Parser::current() const { return tokens_.at(cursor_); }
const Token &Parser::previous() const {
  return tokens_.at(cursor_ ? cursor_ - 1 : 0);
}
bool Parser::at(std::string_view value, std::size_t ahead) const {
  if (recordingExpected_ && ahead == 0 && cursor_ == expectedTokenIndex_)
    recordExpectedSpelling(value);
  const std::size_t idx = std::min(cursor_ + ahead, tokens_.size() - 1);
  return tokenIndex_.matchesAt(idx, tokens_[idx], value);
}
std::size_t Parser::keywordPhraseLength(std::string_view words) const {
  std::size_t offset = 0;
  while (!words.empty()) {
    const auto space = words.find(' ');
    if (!at(words.substr(0, space), offset++)) return 0;
    if (space == std::string_view::npos) break;
    words.remove_prefix(space + 1);
  }
  return offset;
}
std::optional<std::size_t> Parser::privilegeOnOffset(std::string_view recipient, bool allowOnCommit) const {
  std::size_t depth = 0;
  for (std::size_t offset = 0; cursor_ + offset < tokens_.size(); ++offset) {
    if ((offset & 255u) == 0) checkStop(context_);
    if (tokens_[cursor_ + offset].kind == TokenKind::End || at(";", offset) || (!depth && at(recipient, offset))) break;
    if (!depth && at("ON", offset) && (!allowOnCommit || !at("COMMIT", offset + 1))) return offset;
    if (at("(", offset)) ++depth;
    else if (depth && at(")", offset)) --depth;
  }
  return {};
}
bool Parser::eat(std::string_view value) {
  if (!at(value))
    return false;
  take();
  return true;
}
Token Parser::take() {
  if ((cursor_ & 255u) == 0)
    checkStop(context_);
  auto t = current();
  if (t.kind != TokenKind::End)
    ++cursor_;
  return t;
}
void Parser::expect(std::string_view value) {
  if (!eat(value))
    fail("expected '" + std::string(value) + "'", DiagnosticCode::ExpectedToken, std::string(value));
}
void Parser::reportDiagnostic(DiagnosticCode code, SourceRange range, std::string message,
                              std::string expected) const {
  const auto &token = current();
  std::string found;
  if (code == DiagnosticCode::ExpectedToken) {
    if (token.kind == TokenKind::End) found = "<EOF>";
    else if (token.kind == TokenKind::String) found = "<string>";
    else if (token.kind == TokenKind::Number) found = "<number>";
    else if (token.kind == TokenKind::Identifier) found = "<identifier>";
    else if (token.kind == TokenKind::Symbol ||
             (token.kind == TokenKind::Word && token.value.size() <= 48 && reserved(token.value)))
      found = token.value;
  }
  context_.report(code, range, std::move(message), std::move(expected), std::move(found));
}
[[noreturn]] void Parser::fail(std::string message, DiagnosticCode code, std::string expected) const {
  reportDiagnostic(code, current().range, std::move(message), std::move(expected));
  throw ParseFailure{};
}
[[noreturn]] void Parser::failAt(DiagnosticCode code, SourceRange range, std::string message,
                                 std::string expected) const {
  context_.report(code, range, std::move(message), std::move(expected));
  throw ParseFailure{};
}
bool Parser::unreservedNameAhead(std::size_t ahead) const {
  if (ahead >= tokens_.size() - cursor_) return false;
  const std::size_t idx = cursor_ + ahead;
  const auto &token = tokens_[idx];
  return token.kind == TokenKind::Identifier || (token.kind == TokenKind::Word && !tokenIndex_.isReserved(idx));
}
bool Parser::nameToken() const {
  if (recordingExpected_ && cursor_ == expectedTokenIndex_)
    recordExpectedIdentifier();
  return current().kind == TokenKind::Identifier ||
         (current().kind == TokenKind::Word &&
          !(dmlGrammar().mysql && at("XOR")) &&
          (!tokenIndex_.isReserved(cursor_) ||
           contextualIdentifier(current().value) ||
           (dmlGrammar().mysql && (at("VALUE") || (at("CHARSET") && at("(", 1)))) ||
           (dialectSpecFor(context_.dialect).supportsSqliteLooseKeywords && (at("TRUE") || at("FALSE") || at("KEY") || at("VALUE")))));
}
NamePart Parser::namePart(bool qualified) {
  if (recordingExpected_ && cursor_ == expectedTokenIndex_)
    recordExpectedIdentifier();
  const auto &spec = dialectSpecFor({context_.dialect, context_.options.extension});
  const bool qualifiedKeyword = qualified && current().kind == TokenKind::Word &&
      (dmlGrammar().mysql || spec.isFamily(DialectFamily::Postgres));
  const bool snowPos = qualified && lexerDialectTraits({context_.dialect, context_.options.extension}).supportsDollarDigitParam &&
      current().kind == TokenKind::Parameter && current().value.size() > 1 && current().value[0] == '$' && current().value[1] >= '0' && current().value[1] <= '9';
  if (current().kind == TokenKind::Identifier && current().value.empty() && !spec.allowsEmptyIdentifierName) fail("empty quoted identifier");
  if (!nameToken() && !qualifiedKeyword && !snowPos) {
    if (qualified && spec.supportsSqlServerIdentityPseudoCols && (at("IDENTITYCOL") || at("ROWGUIDCOL")))
      fail("SQL Server implicit identity/rowguid column references require attribute binding",DiagnosticCode::UnsupportedSyntax);
    fail("expected identifier (quote reserved names)", DiagnosticCode::ExpectedToken, "identifier");
  }
  auto token = take();
  if (context_.options.extension == SqlExtension::Yellowbrick && token.value.size() > 128) {
    std::size_t boundary = 128;
    while ((static_cast<unsigned char>(token.value[boundary]) & 0xc0) == 0x80) --boundary;
    token.value.resize(boundary);
  }
  return {token.value, token.kind == TokenKind::Identifier,
          token.range};
}
NamePart Parser::declaredAlias() {
  // The completion marker becomes a real output name during lowering.
  // Classify the declaration first so it cannot suggest itself as a column.
  if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
    nameCompletionProbe_->kind = NameCompletionKind::AliasDeclaration;
  return namePart();
}
QualifiedName Parser::qualifiedName(bool allowStar, NameCompletionKind kind, bool columnExpression) {
  noteReferencedName(kind);
  QualifiedName name{namePart()};
  const bool trinoPath = dialectParserTraits(context_.dialect).supportsTrinoStarPath && allowStar;
  const bool clickHousePath = (context_.options.extension == SqlExtension::ClickHouse && allowStar) || context_.options.extension == SqlExtension::DuckDb;
  std::size_t limit = (trinoPath || clickHousePath || ((dialectParserTraits(context_.dialect).allowsEmptyIdentifierName || context_.options.extension == SqlExtension::BigQuery) && allowStar))
      ? std::max<std::size_t>(4, std::min<std::size_t>(64, context_.options.limits.nesting)) : 4;
  // A Doris STRUCT column can have a catalog, database and table prefix.
  // The longer grammar belongs only to value expressions, never to DELETE
  // targets, relation names or ordinary MySQL identifiers.
  const bool dorisPath = columnExpression && isDorisGrammar(context_.options.extension);
  if (dorisPath) limit = 4 + std::min<std::size_t>(detail::dorisCollectionPathLimit(), context_.options.limits.nesting);
  bool oracleRecord = false;
  const bool db2iSystemQualification = !allowStar && context_.options.extension == SqlExtension::Db2ForISystem;
  const auto tupleOrdinalAhead = [&] {
    if (!allowStar || context_.options.extension != SqlExtension::ClickHouse || !at(".")) return false;
    const auto index = cursor_ + (at("-", 1) ? 2u : 1u);
    return at(":", 1) || at("^", 1) || (index < tokens_.size() && tokens_[index].kind == TokenKind::Number);
  };
  while ((!tupleOrdinalAhead() && eat(".")) || (db2iSystemQualification && eat("/"))) {
    if (name.size() == 4 && dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && allowStar) {
      oracleRecord = std::any_of(context_.names.localSymbols().begin(), context_.names.localSymbols().end(),
                                [](const auto &local) { return local.record; });
      if (oracleRecord) limit = std::max<std::size_t>(4, std::min<std::size_t>(64, context_.options.limits.nesting));
    }
    if (name.size() >= limit)
      fail(dorisPath ? "Doris STRUCT 字段路径超过嵌套限制"
                     : clickHousePath ? "ClickHouse tuple path exceeds the identifier depth limit"
                     : trinoPath ? "Trino row path exceeds the identifier depth limit"
                     : oracleRecord ? "PL/SQL record path exceeds the identifier depth limit"
                                    : "at most four name components are supported",
           trinoPath || clickHousePath || dorisPath || oracleRecord ? DiagnosticCode::ResourceLimit : DiagnosticCode::UnsupportedSyntax);
    if (allowStar && eat("*")) {
      name.push_back({"*", false, previous().range});
      break;
    }
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && (context_.options.extension == SqlExtension::None || context_.options.extension == SqlExtension::Dameng) &&
        name.size() <= 2 && current().kind == TokenKind::Word && !nameToken() &&
        detail::hasOracleCollectionMethod(asciiUpper(current().value))) {
      std::vector<std::string> receiver;
      for (const auto &part : name)
        receiver.push_back(canonicalIdentifier(context_.dialect, part.text, part.quoted));
      const auto &names = context_.names;
      const ExternalSymbol *local = nullptr;
      if (names.localScope) {
        local = names.localScope->find(receiver, false);
      } else {
        for (std::size_t i = 0; i < names.locals.size(); ++i) {
          if ((i & 255u) == 0) checkStop(context_);
          if (names.locals[i].name != receiver) continue;
          local = &names.locals[i];
          break;
        }
      }
      if (local && local->oracleCollection) {
        const auto method = take();
        name.push_back({method.value, false, method.range});
        break;
      }
    }
    name.push_back(namePart(true));
  }
  if (cstRecorder_ && !name.empty() && name.back().range.end > name.front().range.begin) {
    cstRecorder_->recordSpan(cst::SyntaxKind::QualifiedName,
                             {name.front().range.begin, name.back().range.end});
  }
  return name;
}
bool Parser::completionNameAhead() const {
  if (!nameCompletionProbe_) return false;
  for (std::size_t i = cursor_; i < tokens_.size(); i += 2) {
    if (tokens_[i].range.begin == nameCompletionProbe_->offset) return true;
    if (i + 1 >= tokens_.size() || tokens_[i + 1].kind != TokenKind::Symbol ||
        tokens_[i + 1].value != ".") break;
  }
  return false;
}
void Parser::noteReferencedName(NameCompletionKind kind) {
  if (kind == NameCompletionKind::None || !completionNameAhead()) return;
  nameCompletionProbe_->kind = kind;
  nameCompletionProbe_->ctes = completionCtes_;
}
void Parser::noteTableColumn(const QualifiedName &table, const std::optional<NamePart> &alias) {
  if (table.empty() || !completionNameAhead()) return;
  const auto canonical = [&](const NamePart &name) {
    return canonicalIdentifier(context_.dialect, name.text, name.quoted);
  };
  auto &site = *nameCompletionProbe_;
  site.kind = NameCompletionKind::TableColumn;
  site.columnTable.clear();
  for (const auto &part : table) site.columnTable.push_back(canonical(part));
  site.columnAlias = alias ? canonical(*alias) : site.columnTable.back();
}
void Parser::noteTableColumn(const ModelTable &table) {
  if (table.name.empty() || !completionNameAhead()) return;
  auto &site = *nameCompletionProbe_; site.kind = NameCompletionKind::TableColumn;
  site.columnTable = table.name; site.columnAlias = table.alias.empty() ? table.name.back() : table.alias;
  if (!table.informixLocation) return;
  const auto &location = *table.informixLocation; site.informixRemoteRelation = location.server.has_value();
  if (location.database) site.informixDatabase = *location.database;
}

void Parser::syntaxNode() {
  if (syntaxNodes_ + astExprCount() + astQueryCount() >=
      context_.options.limits.nodes)
    fail("syntax node limit exceeded", DiagnosticCode::ResourceLimit);
  ++syntaxNodes_;
}
ExprId Parser::node(ModelExpression expr) {
  if (syntaxNodes_ + astExprCount() + astQueryCount() >=
      context_.options.limits.nodes)
    fail("AST node limit exceeded", DiagnosticCode::ResourceLimit);
  for (auto operand : expr.operands)
    if (expr.kind != ExprKind::Call)
      requireScalar(operand);
  if (cstRecorder_ && expr.origin.end > expr.origin.begin) {
    if (expr.dialectOrEmpty().firebirdLiteralCharset) cstRecorder_->recordSpan(cst::SyntaxKind::FirebirdLiteralCharsetExpr, expr.origin);
    if (const auto k = exprSyntaxKind(expr.kind); k != cst::SyntaxKind::Count_) cstRecorder_->recordSpan(k, expr.origin);
  }
  return astAddExpr(std::move(expr));
}
void Parser::requireScalar(ExprId expression) {
  const auto &syntax = astExpr(expression);
  if (syntax.kind == ExprKind::PostgresCompositeWildcard || syntax.kind == ExprKind::TrinoRowWildcard ||
      syntax.kind == ExprKind::TrinoRelationOrRowWildcard)
    fail("composite wildcard is only supported as a projection", DiagnosticCode::UnsupportedSyntax);
  if (syntax.kind != ExprKind::Star || context_.options.extension == SqlExtension::DatabricksSql) return;
  if (postgresTriggerPredicate_ && syntax.name.size() == 2) {
    const auto name = canonicalIdentifier(context_.dialect, syntax.name.front(), !syntax.nameQuoted.empty() && syntax.nameQuoted.front());
    if (name == "old" || name == "new") return;
  }
  fail("wildcard is only supported as a projection or a sole function argument",
       DiagnosticCode::UnsupportedSyntax);
}
std::pair<std::string, int> Parser::binaryOperator() const {
  const DialectProfile profile{context_.dialect, context_.options.extension};
  const auto flags = PrattSessionFlags::fromOptions(context_.options);
  if (at("OR"))
    return {"OR", precedence("OR")};
  if (at("AND"))
    return {"AND", precedence("AND")};
  for (auto op : {"=", "!=", "<>", "<", ">", "<=", ">=", "LIKE", "ILIKE", "RLIKE"}) {
    if (at(op) && ((std::string_view(op) != "ILIKE" && std::string_view(op) != "RLIKE") ||
                   dialectParserTraits(context_.dialect).hasSnowflakeParserRules)) {
      const auto bp = lookupInfixBindingPower(profile, flags, op);
      return {bp.valid() ? std::string(bp.canonicalOp) : (std::string(op) == "!=" ? "<>" : op),
              precedence(op)};
    }
  }
  if (at("+") || at("-") ||
      ((lexerDialectTraits(context_.dialect).isSparkSql ||
        dialectParserTraits(context_.dialect).hasSnowflakeParserRules) && at("||")) ||
      (lexerDialectTraits(context_.dialect).isSparkSql && (at("->") || at("->>"))) ||
      (lexerDialectTraits(context_.dialect).isGoogleSql && (at("|") || at("&") || at("^")))) {
    const auto bp = lookupInfixBindingPower(profile, flags, current().value);
    return {current().value, bp.valid() ? bp.lbp : 80};
  }
  if (at("*") || at("/") || (dialectParserTraits(context_.dialect).hasSnowflakeParserRules && at("%"))) {
    const auto bp = lookupInfixBindingPower(profile, flags, current().value);
    return {current().value, bp.valid() ? bp.lbp : 90};
  }
  return {"", -1};
}
int Parser::defaultPrecedence(std::string_view op) const {
  const DialectProfile profile{context_.dialect, context_.options.extension};
  if (const int prefix = lookupPrefixBindingPower(profile, op); prefix >= 0) {
    return prefix;
  }
  const auto bp = lookupInfixBindingPower(profile, PrattSessionFlags::fromOptions(context_.options), op);
  return bp.valid() ? bp.lbp : 50; // comparison fallback
}
int Parser::mysqlExpressionLevel(ExprId id) const {
  // 0=simple_expr, 1=bit_expr, 2=predicate, 3=bool_pri, 4=expr.
  // Parentheses promote any expression to simple_expr. Read previous() before
  // consuming the following operator: grouping parentheses are not AST nodes.
  const auto &e=astExpr(id);
  if (previous().range.end>e.origin.end) return 0;
  if (e.kind==ExprKind::Unary) return e.value=="NOT"?4:0;
  if (e.kind==ExprKind::TruthTest) return dialectSpecFor(context_.dialect).truthTestPrecedence;
  if (e.kind==ExprKind::IsNull || e.kind==ExprKind::Quantified) return 3;
  if (e.kind==ExprKind::Between || e.kind==ExprKind::In || e.kind==ExprKind::LikeEscape) return 2;
  if (e.kind!=ExprKind::Binary) return 0;
  if (e.value=="AND" || e.value=="OR" || e.value=="XOR") return 4;
  if (e.value=="=" || e.value=="<>" || e.value=="<" || e.value==">" ||
      e.value=="<=" || e.value==">=" || e.value=="NULL_SAFE_EQUAL") return 3;
  if (e.value=="LIKE" || e.value=="NOT LIKE" || e.value=="REGEXP" || e.value=="NOT REGEXP" || e.value=="SOUNDS LIKE" ||
      e.value=="MEMBER OF") return 2;
  return e.value=="CONCAT"?0:1;
}
int Parser::postgresqlNonAssociativeLevel(ExprId id) const {
  const auto &e=astExpr(id);
  if (previous().range.end>e.origin.end) return -1;
  if (e.kind==ExprKind::Between || e.kind==ExprKind::LikeEscape) return 60;
  // IN(list), IS NULL/TRUE and quantified comparisons end in a fixed token
  // rather than a recursive a_expr. PostgreSQL permits chains after them.
  if (e.kind!=ExprKind::Binary) return -1;
  if (e.value=="LIKE" || e.value=="NOT LIKE" || e.value=="ILIKE" || e.value=="NOT ILIKE" ||
      detail::isPostgresSimilarMatchOperator(e.value)) return 60;
  if (e.value=="IS DISTINCT FROM" || e.value=="IS NOT DISTINCT FROM") return 40;
  if (e.value=="=" || e.value=="<>" || e.value=="<" || e.value==">" || e.value=="<=" || e.value==">=") return 50;
  return -1;
}
int Parser::collationPrecedence() const {
  if (dmlGrammar().mysql || dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer)) return 120;
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) || dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) || lexerDialectTraits(context_.dialect).isSparkSql) return 105;
  return -1;
}
QualifiedName Parser::collationName() {
  if (completionNameAhead()) nameCompletionProbe_->collationName = true;
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres)) {
    auto name = qualifiedName();
    if (name.size() > 2)
      fail("collation name allows only a schema qualifier");
    return name;
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && current().kind != TokenKind::Word)
    fail("SQL Server COLLATE requires an unquoted collation name");
  if (dialectParserTraits(context_.dialect).supportsMySqlOrMariaDbBinary && at("BINARY"))
    fail("quote BINARY when it is used as a collation name");
  if ((dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) || dmlGrammar().mysql) &&
      current().kind == TokenKind::String) {
    const auto literal = take();
    return {{literal.value, true, literal.range}};
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) && at("BINARY")) {
    const auto token = take();
    return {{token.value, false, token.range}};
  }
  return {namePart()};
}
ExprId Parser::expression(int minimum, bool postgresqlRestricted, bool enclosingCollation) {
  if (recordingExpected_ && cursor_ == expectedTokenIndex_)
    recordExpectedExpression();
  if (depth_ >= context_.options.limits.nesting || detail::lowCompilerStack())
    fail("expression nesting limit exceeded", DiagnosticCode::ResourceLimit);
  DepthGuard guard(depth_);
  auto begin = current().range.begin;
  ExprId left;
  if (postgresqlRestricted && at("NOT")) fail("NOT requires parentheses in a PostgreSQL BETWEEN lower bound");
  if (at("NOT") && !dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) && minimum>precedence("NOT"))
    fail("NOT in an arithmetic/comparison operand requires parentheses");
  if (eat("NOT")) {
    auto operand = expression(precedence("NOT"),postgresqlRestricted);
    left = node(ExprKind::Unary, {begin, previous().range.end}, "NOT", {}, {operand});
    if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::UnaryExpression, {begin, previous().range.end});
    if (auto *sink = currentExprEventSink()) {
      sink->startNode(cst::SyntaxKind::UnaryExpression);
      sink->finishNode();
    }
  } else if (at("+") || at("-") || (dialectParserTraits(context_.dialect).supportsMySqlOrMariaDbBinary && (at("!") || at("~"))) ||
             ((dialectParserTraits(context_.dialect).supportsPriorConnectByPrefix ||
               context_.options.extension == SqlExtension::EdbAdvancedServer || dialectParserTraits(context_.dialect).hasSnowflakeParserRules) &&
              !at(".", 1) && (at("PRIOR") || at("CONNECT_BY_ROOT")))) {
    if (dialectParserTraits(context_.dialect).allowsEmptyIdentifierName && at("+"))
      fail("Couchbase SQL++ does not support a unary plus");
    auto op = asciiUpper(take().value);
    const bool googleMinimum = dialectParserTraits(context_.dialect).hasGoogleSqlParserRules && op == "-" &&
        current().kind == TokenKind::Number &&
        googleSqlInteger(current().value, true) == std::numeric_limits<std::int64_t>::min();
    const bool sparkSignedLiteral = dialectParserTraits(context_.dialect).hasSparkSqlSignedLiterals &&
        context_.options.extension != SqlExtension::Hive && op == "-" && current().kind == TokenKind::Number;
    auto operand = expression(precedence("UNARY"),postgresqlRestricted);
    if ((googleMinimum || sparkSignedLiteral) && astExpr(operand).kind == ExprKind::Number) {
      // The signed minimum is representable even when its positive magnitude is not.
      auto &literal = astExprMut(operand);
      literal.value.insert(literal.value.begin(), '-');
      literal.origin.begin = begin;
      left = operand;
    } else {
      left = node(ExprKind::Unary, {begin, previous().range.end}, op, {}, {operand});
      if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::UnaryExpression, {begin, previous().range.end});
      if (auto *sink = currentExprEventSink()) {
        sink->startNode(cst::SyntaxKind::UnaryExpression);
        sink->finishNode();
      }
    }
  } else
    left = postfix(window(primary()));
  while (true) {
    if (dialectParserTraits(context_.dialect).supportsColonAssign && context_.options.extension == SqlExtension::None && at(":="))
      fail("MySQL expression assignment requires an unparenthesized user variable");
    if (dialectParserTraits(context_.dialect).supportsMySqlOrTiDbOption &&
        context_.options.extension == SqlExtension::None && (at("->") || at("->>"))) {
      const auto op = current().value;
      const bool unquote = op == "->>";
      if (dialectParserTraits(context_.dialect).supportsColonAssign && !context_.options.mySqlAtLeast(5, 7, unquote ? 13 : 9))
        fail(unquote ? "->> requires MySQL 5.7.13 or later" : "-> requires MySQL 5.7.9 or later",
             DiagnosticCode::UnsupportedVersion);
      const auto &document = astExpr(left);
      if (document.kind != ExprKind::Name || document.origin.begin != begin || previous().range.end != document.origin.end)
        fail("MySQL JSON path operators require a column reference; use JSON_EXTRACT for general expressions");
      take();
      if (completionNameAhead()) nameCompletionProbe_->mySqlJsonArrowPath = true;
      if (current().kind != TokenKind::String) fail("the JSON path operator expects a quoted path literal");
      auto text = take();
      const auto path = node(ExprKind::String, text.range, std::move(text.value), {}, {});
      left = node(ExprKind::Binary, {begin, text.range.end}, op, {}, {left, path}); if (cstRecorder_ && text.range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryExpression, {begin, text.range.end});
      continue;
    }
    if (!enclosingCollation && !postgresqlRestricted && minimum <= collationPrecedence() &&
        (at("COLLATE") || (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset))) {
      const auto &input = astExpr(left);
      const bool repeated = dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && input.kind == ExprKind::Collate &&
                            previous().range.end == input.origin.end;
      if (at("COLLATE")) {
        if (repeated)
          fail("a second SQL Server COLLATE requires parentheses around its operand");
        const auto colBegin = take().range.begin;
        auto collation = collationName(); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::CollateExpr, {begin, previous().range.end});
        left = node(ExprKind::Collate, {begin, previous().range.end}, {},
                     std::move(collation), {left});
        if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres)) left = postfix(left);
        continue;
      }
      if (!repeated && input.kind != ExprKind::Star && input.kind != ExprKind::Row)
        nameCompletionProbe_->collationSuffix = true;
    }
    if (!postgresqlRestricted && at("AT") && !dmlGrammar().mysql) {
      if (const auto zoned = timeZoneSuffix(left, begin, minimum)) {
        left = *zoned;
        continue;
      }
    }
    if (depth_==projectionExpressionDepth_ && trailingProjectionAlias()) break;
    // Compact PostgreSQL/SQLite null tests share the IS predicate precedence.
    // Keep this in the precedence loop: parsing it in primary()/postfix()
    // would incorrectly bind it more tightly than arithmetic expressions.
    if ((dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) || (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && !postgresqlRestricted)) &&
        minimum <= precedence("IS") && (at("ISNULL") || at("NOTNULL") ||
          (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) && at("NOT") && at("NULL", 1)))) {
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && postgresqlNonAssociativeLevel(left)==precedence("IS"))
        fail("non-associative PostgreSQL predicates require parentheses");
      const bool negate = !eat("ISNULL");
      if (negate && !eat("NOTNULL")) {
        expect("NOT");
        expect("NULL");
      }
      left = node(ExprKind::IsNull, {begin, previous().range.end},
                   negate ? "IS NOT NULL" : "IS NULL", {}, {left}); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::IsNullExpr, {begin, previous().range.end});
      continue;
    }
    if (jsonMembershipDialect(context_.dialect) && context_.options.extension == SqlExtension::None &&
        minimum <= precedence("IN")) {
      const bool mysql = dialectParserTraits(context_.dialect).supportsColonAssign;
      const bool supported = !mysql || context_.options.mySqlAtLeast(8, 0, 17);
      using Completion = MySqlMemberCompletion;
      const auto note = [&](Completion site) {
        if (supported && completionNameAhead()) nameCompletionProbe_->mySqlMember = site;
      };
      if (supported && at("NOT") && at("MEMBER", 1) && (at("OF", 2) || at("(", 2)))
        fail("write NOT before the JSON membership predicate");
      if (mysqlExpressionLevel(left) <= 1) note(Completion::Lead);
      const bool followingMember = at("MEMBER") && (at("OF", 1) || at("(", 1) ||
          (nameCompletionProbe_ && cursor_ + 1 < tokens_.size() &&
           tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset));
      if (followingMember) {
        if (!supported)
          fail("MEMBER OF requires MySQL 8.0.17 or later", DiagnosticCode::UnsupportedVersion);
        if (mysqlExpressionLevel(left) > 1)
          fail("MEMBER OF left operand requires parentheses");
        take();
        note(Completion::Tail);
        if (mysql) eat("OF");
        else expect("OF");
        expect("(");
        note(Completion::Document);
        const auto document = expression(100);
    expect(")");
        left = node(ExprKind::Binary, {begin, previous().range.end}, "MEMBER OF", {}, {left, document}); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryExpression, {begin, previous().range.end});
        continue;
      }
    }
    const auto &predSpec = dialectSpecFor({context_.dialect, context_.options.extension});
    const bool negated =
        at("NOT") &&
        (at("IN", 1) || at("BETWEEN", 1) || at("LIKE", 1) ||
         ((predSpec.supportsRegexp && at("REGEXP", 1)) || (predSpec.supportsRlike && at("RLIKE", 1))) ||
         (predSpec.supportsSqliteLooseKeywords && at("GLOB", 1)) ||
         (predSpec.supportsIlike && at("ILIKE", 1)) ||
         (predSpec.supportsSimilarTo && predSpec.isFamily(DialectFamily::Postgres) && at("SIMILAR", 1)));
    // A GBase fragment condition ends at IN dbspace; IN (...) belongs to the condition.
    if (const auto native = dialectPredicate(left, minimum)) {
      left = native;
      continue;
    }
    const bool inPredicate = at("IN") && (!gbaseFragmentPredicate_ || at("(", 1));
    const auto predicate = at("IS") ? "IS"
                           : at("BETWEEN") || (negated && at("BETWEEN", 1))
                               ? "BETWEEN"
                           : inPredicate || (negated && at("IN", 1)) ? "IN"
                           : negated && at("ILIKE", 1)            ? "ILIKE"
                           : negated && at("GLOB", 1)             ? "GLOB"
                                                                  : "LIKE";
    const auto predicatePower = precedence(predicate);
    if (minimum <= predicatePower &&
        (at("IS") || at("BETWEEN") || inPredicate || negated)) {
      if (postgresqlRestricted && (!at("IS") ||
          !(at("DISTINCT",1) || (at("NOT",1) && at("DISTINCT",2)))))
        fail("this predicate requires parentheses in a PostgreSQL BETWEEN lower bound");
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && postgresqlNonAssociativeLevel(left)==predicatePower)
        fail("non-associative PostgreSQL predicates require parentheses");
      if (dmlGrammar().mysql && mysqlExpressionLevel(left)>
          (at("IS")?3:dialectParserTraits(context_.dialect).hasMariaDbParserRules?2:1))
        fail("this predicate operand requires parentheses in this dialect");
      if (negated)
        take();
      if (eat("IS")) {
        bool negate = eat("NOT");
        const bool sqlServer = predSpec.isFamily(DialectFamily::SqlServer);
        const auto distinctStatus = sqlServer
            ? featureStatus(context_.dialect, context_.options, SqlFeature::SqlServerDistinctComparison)
            : FeatureStatus::Unavailable;
        if (sqlServer && completionNameAhead()) {
          auto &choices = nameCompletionProbe_->keywords;
          choices = {"NULL"};
          if (!negate) choices.emplace_back("NOT NULL");
          if (distinctStatus == FeatureStatus::Available) {
            choices.emplace_back("DISTINCT FROM");
            if (!negate) choices.emplace_back("NOT DISTINCT FROM");
          }
        }
        if (predSpec.isFamily(DialectFamily::Postgres) && predSpec.usesCoreSqlGrammar) {
          if (completionNameAhead() && context_.options.postgresAtLeast(16))
            nameCompletionProbe_->postgresJsonPredicate = PostgresJsonPredicateCompletion::Operator;
          if (at("JSON")) {
            left = postgresJsonPredicate(left, begin, negate);
            continue;
          }
        }
        const bool sqlite = predSpec.isFamily(DialectFamily::Sqlite);
        const bool h2 = dialectParserTraits(context_.dialect).hasH2ParserRules;
        const bool portableComparison = dialectParserTraits(context_.dialect).allowsPortableComparisonPredicates;
        if (h2 && completionNameAhead()) {
          auto &choices = nameCompletionProbe_->keywords;
          choices = {"NULL", "TRUE", "FALSE", "UNKNOWN", "DISTINCT FROM"};
          if (!negate) choices.insert(choices.end(), {"NOT NULL", "NOT TRUE", "NOT FALSE",
                                                     "NOT UNKNOWN", "NOT DISTINCT FROM"});
        }
        if (sqlServer && at("DISTINCT") && distinctStatus != FeatureStatus::Available)
          fail("IS [NOT] DISTINCT FROM requires SQL Server 2022 or later", DiagnosticCode::UnsupportedVersion);
        const bool distinctForm = (sqlite || portableComparison || predSpec.isFamily(DialectFamily::Postgres) || sqlServer || dialectParserTraits(context_.dialect).hasSnowflakeParserRules || lexerDialectTraits(context_.dialect).isSparkSql || dialectParserTraits(context_.dialect).hasGoogleSqlParserRules || lexerDialectTraits(context_.dialect).isFlink) && eat("DISTINCT");
        if (sqlite || distinctForm) {
          if (distinctForm) {
            if (completionNameAhead()) nameCompletionProbe_->keywords = {"FROM"};
            expect("FROM");
          }
          ExprId right = 0;
          if (sqlServer && (at("ANY") || at("SOME") || at("ALL")) && at("(", 1)) {
            take(); expect("("); const auto qStart = current().range.begin;
            auto sub = makeExpr(ExprKind::Subquery, {qStart, qStart}, {}, {}, {}); sub.query = nestedQuery();
            expect(")"); sub.origin.end = previous().range.end; right = node(std::move(sub));
          } else right = expression(predicatePower + 1, postgresqlRestricted);
          const bool different = distinctForm != negate;
          if (sqlite && astExpr(right).kind == ExprKind::Null) left = node(ExprKind::IsNull, {begin, previous().range.end}, different ? "IS NOT NULL" : "IS NULL", {}, {left});
          else { left = node(ExprKind::Binary, {begin, previous().range.end}, different ? "IS DISTINCT FROM" : "IS NOT DISTINCT FROM", {}, {left, right}); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryExpression, {begin, previous().range.end}); }
          continue;
        }
        const bool hsql = dialectParserTraits(context_.dialect).hasHsqlDbParserRules;
        if (hsql && completionNameAhead()) {
          auto &choices = nameCompletionProbe_->keywords;
          choices = {"NULL", "TRUE", "FALSE", "UNKNOWN"};
          if (!negate) {
            choices.insert(choices.end(), {"NOT NULL", "NOT TRUE", "NOT FALSE", "NOT UNKNOWN"});
          }
        }
        if ((h2 || hsql || isLakehouseSql(context_.dialect) || dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) || dialectSpecFor(context_.dialect).isFamily(DialectFamily::Firebird) || dmlGrammar().mysql || lexerDialectTraits(context_.dialect).isSparkSql) &&
            (at("TRUE") || at("FALSE") || at("UNKNOWN"))) {
          const auto test = asciiUpper(take().value);
          left = node(ExprKind::TruthTest, {begin, previous().range.end},
                       std::string(negate ? "IS NOT " : "IS ") + test, {}, {left}); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::TruthTestExpr, {begin, previous().range.end});
          continue;
        }
        if (context_.options.extension == SqlExtension::OpenGauss && eat("OF")) { expect("("); do { (void)typeSpec(); } while (eat(",")); expect(")"); left = node(ExprKind::TruthTest, {begin, previous().range.end}, negate ? "IS NOT OF" : "IS OF", {}, {left}); continue; } expect("NULL");
        left = node(ExprKind::IsNull, {begin, previous().range.end}, negate ? "IS NOT NULL" : "IS NULL", {}, {left}); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::IsNullExpr, {begin, previous().range.end});
      } else if (eat("BETWEEN")) {
        bool symmetric = false;
        if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) || dialectParserTraits(context_.dialect).hasH2ParserRules || lexerDialectTraits(context_.dialect).isFlink) {
          symmetric = eat("SYMMETRIC");
          if (!symmetric) eat("ASYMMETRIC");
        }
        // SQLite's first BETWEEN bound is a full expression up to AND;
        // unlike the high bound it can contain equal-precedence comparisons.
        const bool strictMysql=dmlGrammar().mysql && dialectParserTraits(context_.dialect).requiresStrictMysqlLikeOrRegExp;
        const bool pg=dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres);
        auto low = expression(dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) || pg?21:strictMysql?61:
            dmlGrammar().mysql?predicatePower:std::max(51, predicatePower + 1),pg);
        expect("AND");
        auto high = expression(dmlGrammar().mysql?predicatePower:std::max(21, predicatePower + 1));
        left = node(ExprKind::Between,
                     {begin, previous().range.end},
                     std::string(negated ? "NOT BETWEEN" : "BETWEEN") + (symmetric ? " SYMMETRIC" : ""),
                     {},
                     {left, low, high});
        if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::BetweenExpr, {begin, previous().range.end});
      } else if (eat("IN")) {
        if (dialectParserTraits(context_.dialect).hasGoogleSqlParserRules) {
          if (completionNameAhead()) nameCompletionProbe_->keywords = {"UNNEST", "("};
          if (at("UNNEST")) {
            const auto array = googleSqlUnnestArgument();
            left = node(ExprKind::In, {begin, previous().range.end},
                         negated ? "NOT IN UNNEST" : "IN UNNEST", {}, {left, array});
            if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::InExpr, {begin, previous().range.end});
            continue;
          }
        }
        const auto groupBegin = current().range.begin;
        expect("(");
        if (queryAhead() && !(dialectParserTraits(context_.dialect).hasH2ParserRules && at("(") && [&]{ int d = 0; for (std::size_t k = 0; cursor_ + k < tokens_.size(); ++k) { if (at("(", k)) ++d; else if (at(")", k) && --d == 0) return at(",", k + 1); } return false; }())) {
          const auto query = nestedQuery();
    expect(")");
          if (cstRecorder_ && previous().range.end > groupBegin) cstRecorder_->recordSpan(cst::SyntaxKind::SubqueryExpression, {groupBegin, previous().range.end});
          auto e = makeExpr(ExprKind::In,
                 {begin, previous().range.end},
                 negated ? "NOT IN" : "IN",
                 {},
                 {left});
          e.query = query;
          left = node(std::move(e));
          if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::InExpr, {begin, previous().range.end});
          continue;
        }
        std::vector<ExprId> args{left};
        const bool emptyAllowed = dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) ||
            (dialectParserTraits(context_.dialect).hasH2ParserRules &&
             supportsH2ModeFeature(context_.options.extension, H2ModeFeature::EmptyIn));
        if (!emptyAllowed || !at(")"))
          do { if (dialectParserTraits(context_.dialect).hasH2ParserRules && !at("(") && queryAhead()) { auto sq = makeExpr(ExprKind::Subquery, current().range, {}, {}, {}); sq.query = nestedQuery(); args.push_back(node(std::move(sq))); } else args.push_back(expression()); } while (eat(","));
    expect(")");
        if (cstRecorder_ && previous().range.end > groupBegin) cstRecorder_->recordSpan(cst::SyntaxKind::ParenthesizedGroup, {groupBegin, previous().range.end});
        left = node(ExprKind::In,
                     {begin, previous().range.end},
                     negated ? "NOT IN" : "IN",
                     {},
                     std::move(args));
        if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::InExpr, {begin, previous().range.end});
      } else {
        if (dialectParserTraits(context_.dialect).supportsGlobOperator && eat("GLOB")) {
          const auto pattern=expression(predicatePower+1);
          if (at("ESCAPE"))
            fail("SQLite GLOB ESCAPE requires a three-argument function model; unsupported here",DiagnosticCode::UnsupportedSyntax);
          left=node(ExprKind::Binary,{begin,previous().range.end},"NOT GLOB",{}, {left,pattern});
          if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryExpression, {begin, previous().range.end});
          continue;
        }
        if ((dmlGrammar().mysql || predSpec.supportsRlike) && (eat("REGEXP") || eat("RLIKE"))) {
          const auto pattern=expression(dialectParserTraits(context_.dialect).hasTiDbParserRules?100:predicatePower+1);
          left=node(ExprKind::Binary,{begin,previous().range.end},"NOT REGEXP",{}, {left,pattern});
          if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryExpression, {begin, previous().range.end});
          continue;
        }
        const bool similar = predSpec.supportsSimilarTo && predSpec.isFamily(DialectFamily::Postgres) && eat("SIMILAR");
        if (similar) {
          if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
          expect("TO");
        }
        const bool insensitive = !similar && predSpec.supportsIlike && eat("ILIKE");
        if (!similar && !insensitive)
          expect("LIKE");
        const auto patternMinimum=dmlGrammar().mysql && dialectParserTraits(context_.dialect).requiresStrictMysqlLikeOrRegExp?100:predicatePower+1;
        const std::string notOp = similar ? "NOT SIMILAR TO" : insensitive ? "NOT ILIKE" : "NOT LIKE";
        if (!similar && (lexerDialectTraits({context_.dialect, context_.options.extension}).isSparkSql || dialectParserTraits(context_.dialect).hasSnowflakeParserRules) &&
            (at("ANY") || at("SOME") || at("ALL")) && at("(", 1)) {
          left = quantifiedLikePatterns(begin, left, notOp, true);
          if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::QuantifiedExpr, {begin, previous().range.end});
          continue;
        }
        auto right = expression(patternMinimum); std::vector<ExprId> operands{left, right};
        const bool escaped = eat("ESCAPE"); if (escaped) operands.push_back(patternEscapeOperand(std::max(51, patternMinimum)));
        left = node(escaped ? ExprKind::LikeEscape : ExprKind::Binary, {begin, previous().range.end}, notOp, {}, std::move(operands));
        if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(escaped ? cst::SyntaxKind::LikeEscapeExpr : cst::SyntaxKind::BinaryExpression, {begin, previous().range.end});
      }
      continue;
    }
    if (qualifyComparison_ == cursor_) break;
    auto [op, precedence] = binaryOperator();
    if (precedence < minimum || precedence < 0)
      break;
    if (postgresqlRestricted && (op=="LIKE" || op=="ILIKE" || op=="AND" || op=="OR" ||
                                 detail::isPostgresSimilarMatchOperator(op)))
      fail("this operator requires parentheses in a PostgreSQL BETWEEN lower bound");
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && postgresqlNonAssociativeLevel(left)==precedence)
      fail("non-associative PostgreSQL operators require parentheses");
    if (dialectParserTraits(context_.dialect).allowsEmptyIdentifierName) {
      const auto &operand = astExpr(left);
      const auto comparison = [](std::string_view value) {
        return value == "=" || value == "<>" || value == "<" || value == ">" || value == "<=" || value == ">=";
      };
      if (comparison(op) && operand.kind == ExprKind::Binary && comparison(operand.value) &&
          operand.origin.end == previous().range.end && this->precedence(operand.value) == precedence)
        fail("Couchbase SQL++ comparison operators at the same precedence require parentheses");
    }

    if (dmlGrammar().mysql && op!="AND" && op!="OR" && op!="XOR") {
      const bool comparison=op=="=" || op=="<>" || op=="<" || op==">" ||
          op=="<=" || op==">=" || op=="NULL_SAFE_EQUAL";
      const bool predicate=op=="LIKE" || op=="REGEXP" || op=="SOUNDS LIKE";
      const bool simpleConcat = op == "CONCAT" && context_.options.extension != SqlExtension::MariaDbOracle;
      const auto maximum = comparison ? 3 : predicate && dialectParserTraits(context_.dialect).hasMariaDbParserRules ? 2 : simpleConcat ? 0 : 1;
      if (mysqlExpressionLevel(left)>maximum)
        fail("this operator operand requires parentheses in this dialect");
    }
    take();
    if (op == "SIMILAR TO" || op == "SOUNDS LIKE") {
      if (op == "SIMILAR TO" && completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
      expect(op == "SIMILAR TO" ? "TO" : "LIKE");
    }
    if ((op == "=" || op == "<>" || op == "<" || op == ">" || op == "<=" ||
         op == ">=" || (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && postgresRegexMatchOperator(op))) &&
        (at("ANY") || at("ALL") || at("SOME"))) {
      if (postgresqlRestricted)
        fail("quantified comparisons require parentheses in a PostgreSQL BETWEEN lower bound");
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite))
        fail("quantified comparison is unavailable in SQLite",
             DiagnosticCode::UnsupportedSyntax);
      auto quantifier = asciiUpper(take().value);
      const auto groupBegin = current().range.begin;
      expect("(");
      QueryId query=0;
      std::vector<ExprId> operands{left};
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && !queryAhead())
        operands.push_back(expression());
      else
        query=nestedQuery();
    expect(")");
      if (cstRecorder_ && previous().range.end > groupBegin) cstRecorder_->recordSpan(query != 0 ? cst::SyntaxKind::SubqueryExpression : cst::SyntaxKind::ParenthesizedGroup, {groupBegin, previous().range.end});
      auto e = makeExpr(ExprKind::Quantified,
             {begin, previous().range.end},
             op + " " + quantifier,
             {},
             std::move(operands));
      e.query = query;
      left = node(std::move(e));
      if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::QuantifiedExpr, {begin, previous().range.end});
      continue;
    }
    const auto operandMinimum=dmlGrammar().mysql &&
        ((op=="LIKE" && dialectParserTraits(context_.dialect).requiresStrictMysqlLikeOrRegExp) ||
         (op=="REGEXP" && dialectParserTraits(context_.dialect).hasTiDbParserRules))?100:precedence+1;
    if ((op == "LIKE" || op == "ILIKE") && (lexerDialectTraits({context_.dialect, context_.options.extension}).isSparkSql || dialectParserTraits(context_.dialect).hasSnowflakeParserRules) &&
        (at("ANY") || at("SOME") || at("ALL")) && at("(", 1)) {
      left = quantifiedLikePatterns(begin, left, op, false);
      if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::QuantifiedExpr, {begin, previous().range.end});
      continue;
    }
    auto right = parseRecoverableBinaryRhs(begin, operandMinimum, postgresqlRestricted);
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) && op=="GLOB" && at("ESCAPE")) fail("SQLite GLOB ESCAPE requires a three-argument function model; unsupported here",DiagnosticCode::UnsupportedSyntax);
    std::vector<ExprId> operands{left, right}; const bool escaped = (op == "LIKE" || op == "ILIKE" || detail::isPostgresSimilarMatchOperator(op)) && eat("ESCAPE");
    if (escaped) operands.push_back(patternEscapeOperand(std::max(51, operandMinimum)));
    left = node(escaped ? ExprKind::LikeEscape : ExprKind::Binary, {begin, previous().range.end}, std::move(op), {}, std::move(operands));
    if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(escaped ? cst::SyntaxKind::LikeEscapeExpr : cst::SyntaxKind::BinaryExpression, {begin, previous().range.end});
    if (auto *sink = currentExprEventSink()) {
      sink->startNode(escaped ? cst::SyntaxKind::LikeEscapeExpr : cst::SyntaxKind::BinaryExpression);
      sink->finishNode();
    }
  }
  return left;
}
const RoutineDefinition *Parser::oracleAssociativeType(const QualifiedName &type) const {
  if (!dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) || (context_.options.extension != SqlExtension::None && context_.options.extension != SqlExtension::Dameng) ||
      context_.names.environment == SemanticEnvironment::Sql || type.size() > 2 ||
      context_.names.routines.empty()) return nullptr;
  std::vector<std::string> spelling;
  for (const auto &part : type)
    spelling.push_back(canonicalIdentifier(context_.dialect, part.text, part.quoted));
  const auto &routines = context_.names.routines;
  for (std::size_t i = 0; i < routines.size(); ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    if (oracleLocalRoutineMatches(routines[i], spelling))
      return routines[i].oracleAssociativeType ? &routines[i] : nullptr;
  }
  return nullptr;
}
ExprId Parser::oracleAssociativeExpression(QualifiedName type, std::size_t begin, const RoutineDefinition &definition) {
  if (!context_.options.oracleAtLeast(18))
    fail("associative-array qualified expressions require Oracle 18 or later", DiagnosticCode::UnsupportedVersion);
  std::vector<ExprId> choices;
  bool indexed = false;
  if (!at(")")) do {
    if (choices.size() >= context_.options.limits.columnsPerQuery)
      fail("associative array choice limit exceeded", DiagnosticCode::ResourceLimit);
    if (at("FOR")) {
      const auto choice = oracleAssociativeIterator(definition, indexed);
      indexed |= astExpr(choice).oracleOrEmpty().associativeIteration->association != OracleIteratorAssociation::Sequence;
      choices.push_back(choice);
      continue;
    }
    const auto first = current().range.begin;
    auto choice = expression();
    requireScalar(choice);
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords.emplace_back("=>");
      nameCompletionProbe_->keywordPunctuation = true;
    }
    if (eat("=>")) {
      const auto element = expression();
      requireScalar(element);
      choice = node(ExprKind::OracleAssociativeChoice, {first, previous().range.end}, {}, {}, {choice, element});
      indexed = true;
    } else if (indexed || (definition.oracleAssociativeIndex &&
                           valueCategory(*definition.oracleAssociativeIndex) == ValueType::String)) {
      const auto message = indexed ? "positional choices cannot follow indexed choices"
                                   : "a string-indexed associative array requires an explicit index";
      failAt(DiagnosticCode::InvalidQueryShape, astExpr(choice).origin, message);
    }
    choices.push_back(choice);
  } while (eat(","));
  expect(")");
  return node(ExprKind::Call, {begin, previous().range.end}, {}, std::move(type), std::move(choices));
}

ExprId Parser::callArgument(const QualifiedName &routine, std::size_t index,
                            std::unordered_set<std::string> &usedNames, bool procedure, bool remote) {
  if (procedure && context_.options.extension == SqlExtension::Dameng && index >= damengModuleParameterLimit)
    fail("a Dameng module accepts at most 2100 arguments", DiagnosticCode::InvalidQueryShape);
  if (index >= context_.options.limits.columnsPerQuery)
    fail("routine argument limit exceeded", DiagnosticCode::ResourceLimit);
  const bool postgres = dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres);
  const bool oracle = dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle);
  if (isPostgresVariadicArgToken(postgres, current(), tokens_[std::min(cursor_ + 1, tokens_.size() - 1)])) take();
  const bool association = (postgres || oracle || dialectParserTraits(context_.dialect).hasSnowflakeParserRules || context_.options.extension == SqlExtension::BigQuery || (lexerDialectTraits(context_.dialect).isSparkSql && context_.options.extension != SqlExtension::Hive)) && nameToken() &&
      (at("=>", 1) || (postgres && at(":=", 1)));
  const bool sqlServerFunction = dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && !procedure && routine.size() >= 2;
  if (!remote && (postgres || oracle || sqlServerFunction) && completionNameAhead()) {
    CallArgumentSite site{{}, index, usedNames, procedure, association};
    for (const auto &part : routine)
      site.routine.push_back(canonicalIdentifier(context_.dialect,
          part.text, part.quoted));
    if (!procedure && index == 1 && context_.options.extension == SqlExtension::DuckDb)
      nameCompletionProbe_->duckDbLambdaArgument = duckDbLambdaFunction(site.routine);
    nameCompletionProbe_->callArgument = std::move(site);
  }
  if (association) {
    const auto parameter = namePart();
    const auto spelling = canonicalIdentifier(context_.dialect,
        parameter.text, parameter.quoted);
    if (!usedNames.insert(spelling).second)
      fail("duplicate named routine argument " + spelling);
    const auto notation = take().value;
    const auto value = expression();
    requireScalar(value);
    return node(ExprKind::NamedArgument, {parameter.range.begin, previous().range.end},
                 notation, {parameter}, {value});
  }
  if (!usedNames.empty())
    fail("a positional argument cannot follow a named argument");
  return procedure ? expression() : functionArgument(routine, index);
}

ExprId Parser::functionArgument(const QualifiedName &name,std::size_t index) {
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && name.size() >= 2 && eat("DEFAULT"))
    return node(ExprKind::Default, previous().range, {}, {}, {});
  if (!dmlGrammar().mysql || name.size()!=1 || name.front().quoted) return expression();
  const auto function=asciiUpper(name.front().text);
  const bool offset=(function=="NTILE" && index==0) ||
      ((function=="LAG" || function=="LEAD") && index==1);
  if (dialectParserTraits(context_.dialect).hasMySqlCoreOffsetLimit && offset) {
    const auto token=current();
    if (token.kind==TokenKind::Number) {
      std::uint64_t value=0;
      const auto converted=std::from_chars(token.value.data(),token.value.data()+token.value.size(),value);
      if (token.value.empty() || converted.ec!=std::errc{} || converted.ptr!=token.value.data()+token.value.size())
        fail("this MySQL window argument requires an unsigned integer literal, parameter or routine variable");
      return primary();
    }
    if (token.kind==TokenKind::Parameter ||
        (token.kind==TokenKind::Variable && token.value.size()>1 && token.value[1]!='@')) return primary();
    if (nameToken()) {
      if (at("(",1) || at(".",1)) fail("this MySQL window argument requires a bare routine variable");
      const auto begin=cursor_;
      const auto id=primary();
      auto &argument=astExprMut(id);
      if (cursor_!=begin+1 || argument.kind!=ExprKind::Name || argument.name.size()!=1)
        fail("this MySQL window argument requires a bare routine variable");
      argument.value="MYSQL_ROUTINE_INTEGER";
      return id;
    }
    fail("this MySQL window argument requires an unsigned integer literal, parameter or routine variable");
  }
  if (dialectParserTraits(context_.dialect).hasTiDbParserRules && (function=="LAG" || function=="LEAD") && index==1) {
    if (current().kind!=TokenKind::Number && current().kind!=TokenKind::Parameter)
      fail("TiDB LAG/LEAD offsets require a numeric literal or parameter");
    return primary();
  }
  if ((function=="NTH_VALUE" && index==1 && dialectParserTraits(context_.dialect).requiresStrictMysqlLikeOrRegExp) ||
      (function=="NTILE" && index==0 && dialectParserTraits(context_.dialect).hasTiDbParserRules)) return expression(100);
  return expression();
}
ExprId Parser::patternEscapeOperand(int minimum) {
  const bool tidb=dialectParserTraits(context_.dialect).hasTiDbParserRules;
  if (tidb && current().kind!=TokenKind::String)
    fail("TiDB ESCAPE requires a string literal");
  const auto id=expression(minimum);
  if (tidb && astExpr(id).kind!=ExprKind::String)
    fail("TiDB ESCAPE requires a string literal");
  return id;
}
// Look ahead without consuming tokens or creating AST nodes. PostgreSQL's
// type 'text' syntax overlaps function calls with string aliases; other
// frontends only recognize their supported direct temporal prefixes.
void Parser::parse() {
  struct RestoreRecovery {
    bool &flag;
    bool previous;
    ~RestoreRecovery() { flag = previous; }
  } restoreRecovery{recoveryEnabled_, recoveryEnabled_};
  struct SyncLookaheadStats {
    std::size_t &dst;
    const std::size_t &src;
    ~SyncLookaheadStats() { dst = src; }
  } syncLookaheadStats{context_.lookaheadMemoHits, lookaheadMemo_.hits};
  recoveryEnabled_ = true;
  struct RestoreExtension {
    SqlExtension &active;
    SqlExtension initial;
    ~RestoreExtension() { active = initial; }
  } restoreExtension{context_.options.extension, context_.options.extension};
  std::size_t count = 0;
  bool batchExclusive=false;
  const bool initialQuotedIdentifier = context_.options.tsqlQuotedIdentifier();
  bool quotedIdentifier = initialQuotedIdentifier;
  std::size_t quotesClassifiedThrough = 0;
  auto sourceToken = context_.tokens.begin();
  const auto quoteSetting = [&](std::size_t index) {
    return detail::isSqlServerQuoteChangingSet(tokens_, index, context_);
  };
  while (current().kind != TokenKind::End) {
    if (eat(";"))
      continue;
    if (++count > context_.options.limits.statements) {
      context_.report(DiagnosticCode::ResourceLimit, current().range,
                      "statement limit exceeded");
      break;
    }
    const auto stmtByteBegin = current().range.begin;
    try {
      // Double quotes have the same lexical extent in either mode. Scan each
      // interval once and stop before the next SET that can change its mode.
      if (quotedIdentifier != initialQuotedIdentifier && cursor_ >= quotesClassifiedThrough && !quoteSetting(cursor_)) {
        const auto quotedKind = quotedIdentifier ? TokenKind::Identifier : TokenKind::String;
        auto i = cursor_;
        for (; i < tokens_.size(); ++i) {
          if ((i & 255u) == 0) checkStop(context_);
          auto &token = tokens_[i];
          if (token.kind == TokenKind::End || quoteSetting(i)) break;
          if ((token.kind != TokenKind::String && token.kind != TokenKind::Identifier) ||
              context_.source.text()[token.range.begin] != '"') continue;
          token.kind = quotedKind;
          while (sourceToken->range.begin < token.range.begin) ++sourceToken;
          sourceToken->kind = quotedKind;
        }
        quotesClassifiedThrough = i;
      }
      if (batchExclusive && at("GO"))
        fail("SQL Server GO client batch boundaries require a separate script model",DiagnosticCode::UnsupportedSyntax);
      if (batchExclusive)
        fail("SQL Server schema/view definition requires a separate batch");
      statementRecovered_ = false;
      beforeStatementParsed();
      auto parsed=statement();
      parsed.recovered = statementRecovered_;
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && parsed.ddl &&
          detail::isSqlServerBatchExclusiveDdl(parsed.kind,parsed.ddl->object)) {
        if (!parsed_.items.empty())
          fail("SQL Server schema/view definition must begin a separate batch");
        if (parsed.ddl->object==ObjectKind::Schema &&
            (at("CREATE") || at("GRANT") || at("DENY") || at("REVOKE")))
          fail("SQL Server CREATE SCHEMA elements require a nested definition model",DiagnosticCode::UnsupportedSyntax);
        batchExclusive=true;
      }
      if (parsed.ext().sqlServerSet && context_.options.extension != SqlExtension::Babelfish)
        quotedIdentifier = detail::sqlServerQuotedIdentifierChange(*parsed.ext().sqlServerSet)
                               .value_or(quotedIdentifier);
      if (dialectParserTraits(context_.dialect).hasH2ParserRules) {
        parsed.mutExt().h2ActiveMode = context_.options.extension;
        if (parsed.ext().h2SetMode) context_.options.extension = parsed.ext().h2SetMode->extension;
      }
      afterStatementParsed(parsed);
      if (!parsed.recovered)
        parsed_.items.push_back(std::move(parsed));
    } catch (const ParseFailure &) {
      // Recover at statement boundaries; never treat a partial statement as
      // valid.
      const auto errBegin = current().range.begin;
      while (current().kind != TokenKind::End && !at(";"))
        take();
      if (cstRecorder_) {
        if (previous().range.end > errBegin) {
          cstRecorder_->recordSpan(cst::SyntaxKind::ErrorNode, {errBegin, previous().range.end});
        } else if (errBegin > stmtByteBegin) {
          cstRecorder_->recordSpan(cst::SyntaxKind::ErrorNode, {stmtByteBegin, errBegin});
        } else if (current().kind != TokenKind::End && current().range.end > current().range.begin) {
          cstRecorder_->recordSpan(cst::SyntaxKind::ErrorNode, current().range);
        }
      }
      if (context_.diagnostics.size() >=
          std::max<std::size_t>(1, context_.options.limits.diagnostics))
        break;
    }
    eat(";"); if (context_.options.extension == SqlExtension::Dameng) eat("/"); if (!batchExclusive && dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && at("GO")) take();
    if (cstRecorder_ && previous().range.end > stmtByteBegin) {
      cstRecorder_->recordSpan(cst::SyntaxKind::Statement, {stmtByteBegin, previous().range.end});
    }
  }
}
} // namespace quesail::sql::compiler
