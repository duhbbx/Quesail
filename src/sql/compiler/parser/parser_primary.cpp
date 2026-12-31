// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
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
} // namespace
bool Parser::typedLiteralAhead() const {
  if (dialectParserTraits(context_.dialect).hasGoogleSqlParserRules &&
      (at("NUMERIC") || (context_.options.extension != SqlExtension::Spanner &&
                         (at("DECIMAL") || at("BIGNUMERIC") || at("BIGDECIMAL") || at("DATETIME")))) &&
      cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String)
    return true;
  if (dialectParserTraits(context_.dialect).hasH2ParserRules && at("JSON") &&
      cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String)
    return true;
  if (ddlGrammar().postgres) {
    if (!typeNameToken() && !(nameToken() && at(".",1))) return false;
    if (at(".",1) && !nameToken()) return false;
  } else if(!nameToken() && !at("TIME") && !at("TIMESTAMP") && !at("DATE"))return false;
  auto word=[&](std::size_t at){return at<tokens_.size()?asciiUpper(tokens_[at].value):std::string{};};
  const auto base=word(cursor_);
  if (!ddlGrammar().postgres) {
    const bool dm = context_.options.extension == SqlExtension::Dameng;
    if (base != "DATE" && base != "TIME" && base != "TIMESTAMP" && !(dm && base == "DATETIME")) return false;
    if (dm && tokens_[cursor_].kind == TokenKind::Identifier) return false;
    auto next = cursor_ + 1;
    if ((ddlGrammar().h2 || dialectSpecFor(context_.dialect).isFamily(DialectFamily::Firebird) || dm) && base != "DATE" &&
        (word(next) == "WITH" || word(next) == "WITHOUT") &&
        word(next + 1) == "TIME" && word(next + 2) == "ZONE")
      next += 3;
    return next < tokens_.size() && tokens_[next].kind == TokenKind::String;
  }
  auto i=cursor_+1;
  auto identifier=[&](std::size_t index){return index<tokens_.size() &&
    (tokens_[index].kind==TokenKind::Word || tokens_[index].kind==TokenKind::Identifier);};
  while(word(i)=="." && identifier(i+1))i+=2;
  if((base=="DOUBLE" && word(i)=="PRECISION") ||
     ((base=="CHAR" || base=="CHARACTER" || base=="BIT") && word(i)=="VARYING"))++i;
  if(word(i)=="(") {
    ++i;
    // Type arguments are a flat list, never expressions. Let typeSpec report
    // precise errors after the shape has been established.
    while(i<tokens_.size() && tokens_[i].kind!=TokenKind::End && word(i)!=")") {
      if(tokens_[i].kind!=TokenKind::Number && tokens_[i].kind!=TokenKind::String &&
         word(i)!="," && word(i)!="-" && word(i)!="+" && word(i)!="*" && word(i)!="MAX")return false;
      ++i;
    }
    if(word(i)!=")")return false;
    ++i;
  }
  if((base=="TIME" || base=="TIMESTAMP") && (word(i)=="WITH" || word(i)=="WITHOUT")) {
    ++i;if(word(i)=="LOCAL")++i;
    if(word(i)!="TIME" || word(i+1)!="ZONE")return false;
    i+=2;
  }
  while(word(i)=="[" && word(i+1)=="]")i+=2;
  return i<tokens_.size() && tokens_[i].kind==TokenKind::String;
}
ExprId Parser::typedLiteral() {
  const auto begin=current().range.begin;
  const auto base=asciiUpper(current().value);
  if (ddlGrammar().sqlserver || ddlGrammar().sqlite ||
      (ddlGrammar().oracle && base == "TIME" && context_.options.extension != SqlExtension::Dameng))
    fail("typed temporal literal is unavailable in this dialect",DiagnosticCode::ExpectedToken);
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Firebird) && (at("WITH", 1) || at("WITHOUT", 1))) {
    take();
    fail("Firebird temporal literals specify the zone inside the string. Use CAST for a type modifier");
  }
  if (context_.options.extension == SqlExtension::Dameng && (at("WITH", 1) || at("WITHOUT", 1)))
    fail("Dameng temporal literals specify the offset inside the string", DiagnosticCode::ExpectedToken);
  auto type=typeSpec(true);
  if(current().kind!=TokenKind::String)fail("typed literal requires a string value");
  if(type.arrayDimensions)fail("array typed literals require CAST or :: syntax",DiagnosticCode::ExpectedToken);
  auto value = dialectParserTraits(context_.dialect).hasGoogleSqlParserRules ? googleSqlLiteralChunks(true) : take();
  if (cstRecorder_) { if (type.origin.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin); if (value.range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypedLiteralExpr, {begin, value.range.end}); }
  auto result = makeExpr(ExprKind::TypedLiteral,{begin,value.range.end},std::move(value.value),{}, {});
  result.castType=std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
  return node(std::move(result));
}
ExprId Parser::arrayConstructor(bool named) {
  const auto start=current().range.begin;
  if (depth_ >= context_.options.limits.nesting || detail::lowCompilerStack())
    fail("array constructor nesting limit exceeded",DiagnosticCode::ResourceLimit);
  DepthGuard guard(depth_);
  if (named) expect("ARRAY");
  expect("[");
  std::vector<ExprId> elements;
  if (!eat("]")) {
    const bool duckDb = context_.options.extension == SqlExtension::DuckDb;
    const bool unrestrictedElements = duckDb || dialectParserTraits(context_.dialect).hasSnowflakeParserRules ||
                                      context_.options.extension == SqlExtension::ClickHouse ||
                                      isOlapExtension(context_.options.extension) || context_.options.extension == SqlExtension::BigQuery;
    const bool bracketRows = !unrestrictedElements && at("[");
    if (bracketRows && dialectParserTraits(context_.dialect).hasH2ParserRules)
      fail("H2 nested arrays require ARRAY before each nested array");
    do {
      if (dialectParserTraits(context_.dialect).hasGoogleSqlParserRules && at("]")) fail("expected an array element after ','");
      if (!unrestrictedElements && at("[") != bracketRows) fail("nested bracket arrays require a list of bracket rows");
      const bool clickHouse = context_.options.extension == SqlExtension::ClickHouse;
      if (clickHouse && elements.size() >= context_.options.limits.columnsPerQuery)
        fail("ClickHouse collection argument limit exceeded", DiagnosticCode::ResourceLimit);
      elements.push_back(bracketRows?arrayConstructor(false):expression());
      if (clickHouse && eat("AS")) (void)namePart(true); if (clickHouse || isDorisGrammar(context_.options.extension)) requireScalar(elements.back()); if (duckDb && elements.size() == 1 && eat("FOR")) { do { (void)namePart(true); } while (eat(",")); expect("IN"); elements.push_back(expression()); if (eat("IF")) elements.push_back(expression()); break; }
    } while (eat(",") && !(duckDb && at("]")));
    expect("]");
  }
  return node(ExprKind::ArrayConstructor,{start,previous().range.end},named?"ARRAY":"[]",{},std::move(elements));
}
bool isOracleCursorAttribute(std::string_view name) {
  return std::find(std::begin(oracleCursorAttributes), std::end(oracleCursorAttributes), name) !=
         std::end(oracleCursorAttributes);
}
ExprId Parser::mySqlLiteral(std::string introducer) {
  const auto begin = current().range.begin;
  if (!introducer.empty()) take();
  auto token = current();
  if (token.kind != TokenKind::String && token.kind != TokenKind::BinaryLiteral)
    fail("a MySQL character-set introducer requires a string, bit or hexadecimal literal");
  const bool binary = token.kind == TokenKind::BinaryLiteral;
  if (binary && !mySqlBinaryLiteral(token.value))
    fail("invalid MySQL binary literal; quoted hexadecimal digits must occur in pairs");
  take();
  if (!binary && (introducer.empty() || !dialectParserTraits(context_.dialect).hasTiDbParserRules))
    while (current().kind == TokenKind::String) token.value += take().value;
  auto value = makeExpr(binary ? ExprKind::BinaryLiteral : ExprKind::String,
             {begin, previous().range.end}, std::move(token.value), {}, {}); if (cstRecorder_ && (binary || !introducer.empty() || previous().range.end > token.range.end) && previous().range.end > begin) cstRecorder_->recordSpan(binary ? cst::SyntaxKind::BinaryLiteralExpr : cst::SyntaxKind::StringLiteral, {begin, previous().range.end});
  if (!introducer.empty()) value.mysqlMut().literalIntroducer = std::move(introducer);
  return node(std::move(value));
}
ExprId Parser::primary() {
  if (recordingExpected_ && cursor_ == expectedTokenIndex_)
    recordExpectedExpression();
  if (!oracleIteratorScopes_.empty()) noteOracleIteratorLocals();
  if (postgresPublicationFilterTable_ && completionNameAhead()) {
    noteTableColumn(*postgresPublicationFilterTable_);
    nameCompletionProbe_->postgresPublicationFilter = true;
  }
  if (const auto *index = mysqlExpressionIndex_ ? mysqlExpressionIndex_ : tiDbPartialIndex_;
      index && completionNameAhead()) {
    const auto &owner = *index;
    noteTableColumn(owner.object == ObjectKind::Index ? owner.indexedTable : owner.name);
    auto &site = *nameCompletionProbe_;
    site.kind = NameCompletionKind::MySqlIndexColumn;
    site.mysqlIndexDeclaration = mysqlIndexDefiningTable_;
    if (!site.mysqlIndexExpression)
      for (const auto &column : owner.definitions) {
        if (mysqlIndexDefiningTable_ && column.identity == IdentityKind::AutoIncrement) continue;
        site.mysqlInlineIndexColumns.push_back(column.name);
      }
    site.mysqlIndexExpression = true;
    site.tiDbPartialIndexColumn = tiDbPartialIndex_ != nullptr;
  }
  if (tiDbSnapshotExpression_ && completionNameAhead())
    tiDbSnapshotNote(TiDbSnapshotCompletion::Value, {});
  if (oracleFlashbackExpression_ != OracleFlashbackCompletion::None && completionNameAhead())
    nameCompletionProbe_->oracleFlashback = oracleFlashbackExpression_;
  if (oraclePaginationExpression_ && completionNameAhead()) {
    nameCompletionProbe_->oraclePagination = true;
    nameCompletionProbe_->oraclePaginationValue = true;
    nameCompletionProbe_->keywordPunctuation = true;
  }
  if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset &&
      nameToken())
    nameCompletionProbe_->expression = true;
  if (const auto expression = specializedValue()) return expression;
  if (oracleReturning_) {
    const auto available = featureStatus(context_.dialect, context_.options, SqlFeature::OracleReturningRowVersion);
    if (completionNameAhead() && available == FeatureStatus::Available &&
        current().range.begin == nameCompletionProbe_->offset) {
      nameCompletionProbe_->keywords.emplace_back("OLD");
      nameCompletionProbe_->keywords.emplace_back("NEW");
    }
    const bool rowKeyword = at("OLD") || at("NEW");
    if (rowKeyword && !at(".", 1)) {
      const auto &next = tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1));
      const bool nextIsName = next.kind == TokenKind::Identifier ||
          (next.kind == TokenKind::Word && !reserved(next.value));
      if (available != FeatureStatus::Available && nextIsName)
        fail("explicit OLD and NEW values in RETURNING require Oracle 23ai or later",
             DiagnosticCode::UnsupportedVersion);
      if (available == FeatureStatus::Available) {
        const auto version = take();
        if (completionNameAhead()) {
          nameCompletionProbe_->expression = true;
          nameCompletionProbe_->oracleReturningColumn = true;
        }
        auto name = qualifiedName();
        const SourceRange columnRange{name.front().range.begin, name.back().range.end};
        const auto column = node(ExprKind::Name, columnRange, {}, std::move(name), {});
        return node(ExprKind::OracleReturningColumn, {version.range.begin, previous().range.end},
                     asciiUpper(version.value), {}, {column});
      }
    }
  }
  if (at("[") && (context_.options.extension == SqlExtension::ClickHouse || isOlapExtension(context_.options.extension)))
    return arrayConstructor(false);
  if (!lambdaScopes_.empty()) noteLambdaLocals();
  if (context_.options.extension == SqlExtension::DuckDb) {
    if (at("[")) return arrayConstructor(false);
    if (duckDbLambdaAhead()) return lambdaExpression();
    if (at("LAMBDA")) fail("DuckDB expects a lambda declaration or a quoted column name");
    if (at("COLUMNS") && at("(", 1)) return duckDbColumnSelector();
  }
  if (jsonMembershipDialect(context_.dialect) && context_.options.extension == SqlExtension::None &&
      (dialectParserTraits(context_.dialect).supportsMySqlUnversionedArrayIndex || context_.options.mySqlAtLeast(8, 0, 17)) &&
      at("MEMBER") && at("(", 1))
    fail("use MEMBER OF as an infix JSON predicate");
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && usesCoreSqlGrammar(context_.options.extension) &&
      at("JSON_TABLE") && at("(", 1))
    fail("PostgreSQL JSON_TABLE requires a relational source");
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && usesCoreSqlGrammar(context_.options.extension) &&
      at("(", 1) && (at("JSON_EXISTS") || at("JSON_VALUE") || at("JSON_QUERY"))) {
    const auto function = take();
    expect("(");
    return postgresJsonFunction({{function.value, false, function.range}}, function.range.begin);
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Db2))
    if (const auto value = readDb2Register()) return *value;
  auto token = current();
  if (syntaxDialectTraits(context_.dialect).isMySql) {
    const bool clickHouse = context_.options.extension == SqlExtension::ClickHouse;
    if (!clickHouse && token.kind == TokenKind::Word && !at(".", 1)) {
      if (at("N") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String &&
          token.range.end == tokens_[cursor_ + 1].range.begin &&
          context_.source.slice(tokens_[cursor_ + 1].range).front() == '\'')
        return mySqlLiteral("N");
      if (!token.value.empty() && token.value.front() == '_' && !mySqlLiteralCharacterSet(token.value).empty())
        return mySqlLiteral(token.value);
    }
    if ((!clickHouse && token.kind == TokenKind::String) || token.kind == TokenKind::BinaryLiteral) return mySqlLiteral();
  }
  if (sqliteJsonWalkAhead())
    fail("SQLite JSON walkers require a FROM source");
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && at("(", 1) &&
      (at("CONTAINSTABLE") || at("FREETEXTTABLE")))
    fail("SQL Server ranked full-text functions require a FROM source");
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && context_.options.extension == SqlExtension::None &&
      token.kind == TokenKind::BinaryLiteral) {
    auto bits = take(); if (cstRecorder_ && bits.range.end > bits.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryLiteralExpr, bits.range);
    return node(ExprKind::BinaryLiteral, bits.range, std::move(bits.value), {}, {});
  }
  if (dialectParserTraits(context_.dialect).supportsTrinoStarPath && token.kind == TokenKind::BinaryLiteral) {
    const auto payload = std::string_view(token.value).substr(2, token.value.size() - 3);
    const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::TrinoUnicodeBinaryWhitespace);
    const bool unicodeWhitespace = status == FeatureStatus::Available;
    auto bytes = detail::parseTrinoBinaryLiteralDigits(payload, unicodeWhitespace);
    if (!bytes) {
      if (!unicodeWhitespace && detail::parseTrinoBinaryLiteralDigits(payload, true))
        fail("this binary literal whitespace requires Trino 377 or later",
             status == FeatureStatus::Unavailable ? DiagnosticCode::UnsupportedSyntax : DiagnosticCode::UnsupportedVersion);
      fail("binary literals require pairs of hexadecimal digits");
    }
    take(); if (cstRecorder_ && token.range.end > token.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryLiteralExpr, token.range);
    return node(ExprKind::BinaryLiteral, token.range, std::move(*bytes), {}, {});
  }
  if (dialectParserTraits(context_.dialect).allowsSqliteOrH2BlobLiteral &&
      token.kind == TokenKind::BinaryLiteral) {
    auto bytes = token.value.substr(2, token.value.size() - 3);
    if (dialectParserTraits(context_.dialect).hasH2ParserRules)
      bytes.erase(std::remove(bytes.begin(), bytes.end(), ' '), bytes.end());
    if (bytes.size() % 2 || bytes.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
      fail("binary literals require pairs of hexadecimal digits");
    take(); if (cstRecorder_ && token.range.end > token.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryLiteralExpr, token.range);
    return node(ExprKind::BinaryLiteral, token.range, asciiUpper(bytes), {}, {});
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && token.kind == TokenKind::BinaryLiteral) {
    const auto bytes = token.value.substr(2);
    if (bytes.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
      fail("invalid SQL Server binary literal");
    take(); if (cstRecorder_ && token.range.end > token.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryLiteralExpr, token.range);
    return node(ExprKind::BinaryLiteral, token.range, asciiUpper(bytes), {}, {});
  }
  if (dialectParserTraits(context_.dialect).allowsFirebirdOrMonetDbHexLiteral &&
      token.kind == TokenKind::BinaryLiteral) {
    auto bytes = take(); if (cstRecorder_ && bytes.range.end > bytes.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryLiteralExpr, bytes.range);
    return node(ExprKind::BinaryLiteral, bytes.range, std::move(bytes.value), {}, {});
  }
  if (!at(".", 1) &&
      ((dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) &&
        (at("LEVEL") || (!at("(", 1) && (at("CONNECT_BY_ISLEAF") || at("CONNECT_BY_ISCYCLE"))))) ||
       (dialectParserTraits(DialectProfile{context_.dialect, context_.options.extension}).supportsOpenGaussConnectByPseudoColumns && !at("(", 1) &&
        (at("CONNECT_BY_ISLEAF") || at("CONNECT_BY_ISCYCLE"))))) {
    take();
    return node(ExprKind::HierarchyValue, token.range, asciiUpper(token.value), {}, {});
  }
  if ((token.kind==TokenKind::Word || token.kind==TokenKind::Identifier) && at("(",1) &&
      nativeFunctionNeedsAdjacentParen(context_.dialect,token.value)) {
    if (token.kind==TokenKind::Identifier)
      fail("quoted native-function spellings require deployed routine binding",DiagnosticCode::UnsupportedSyntax);
    const auto gap=context_.source.slice({token.range.end,tokens_[cursor_+1].range.begin});
    const bool whitespace=std::all_of(gap.begin(),gap.end(),[](unsigned char ch) {
      return ch==' ' || ch=='\t' || ch=='\n' || ch=='\r' || ch=='\f' || ch=='\v';
    });
    const bool commentTrivia=dialectParserTraits(context_.dialect).hasMariaDbParserRules && context_.options.mysqlIgnoreSpace;
    if (!gap.empty() && (!context_.options.mysqlIgnoreSpace || (!whitespace && !commentTrivia)))
      fail("separated native-function names require IGNORE_SPACE or generic routine binding",DiagnosticCode::UnsupportedSyntax);
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && context_.options.extension == SqlExtension::None) {
    if (at("NEXT") && at("VALUE", 1) && at("FOR", 2))
      return sqlServerSequenceValue();
    const auto partitionSymbol = [&](std::size_t offset) {
      const auto &symbol = tokens_[std::min(cursor_ + offset, tokens_.size() - 1)];
      return symbol.kind == TokenKind::Symbol && asciiUpper(symbol.value) == "$PARTITION";
    };
    if (partitionSymbol(0) || (nameToken() && at(".", 1) && partitionSymbol(2)))
      return sqlServerPartitionValue();
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && token.kind==TokenKind::Symbol &&
      !token.value.empty() && token.value.front()=='$' && asciiUpper(token.value)=="$ACTION") {
    if (!mergeOutput_) fail("$action is only available in SQL Server MERGE OUTPUT");
    take();
    return node(ExprKind::MergeAction,token.range,{}, {}, {});
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && usesCoreSqlGrammar(context_.options.extension) &&
      at("MERGE_ACTION") && at("(", 1)) {
    if (!context_.options.postgresAtLeast(17))
      fail("MERGE_ACTION() requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
    take();
    expect("(");
    expect(")");
    if (!mergeOutput_)
      fail("MERGE_ACTION() requires the RETURNING list of a PostgreSQL MERGE", DiagnosticCode::InvalidQueryShape);
    return node(ExprKind::MergeAction,{token.range.begin,previous().range.end},"MERGE_ACTION",{}, {});
  }
  const bool redshift = context_.options.extension == SqlExtension::Redshift;
  const bool nativeArray = (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && !redshift) ||
                           dialectParserTraits(context_.dialect).hasH2ParserRules;
  const bool trino = dialectParserTraits(context_.dialect).supportsTrinoStarPath;
  if ((nativeArray || trino) && at("ARRAY") && at("[",1))
    return arrayConstructor(true);
  if (dialectParserTraits(context_.dialect).allowsBracketArrayConstructor && at("[")) return arrayConstructor(false);
  if (nativeArray && at("ARRAY") && at("(",1)) {
    take();
    const auto groupBegin = current().range.begin;
    expect("(");
    if (!queryAhead()) fail("ARRAY(...) requires a query");
    const auto query=nestedQuery();
    expect(")");
    if (cstRecorder_ && previous().range.end > groupBegin) {
      cstRecorder_->recordSpan(cst::SyntaxKind::SubqueryExpression, {groupBegin, previous().range.end});
    }
    auto value = makeExpr(ExprKind::ArrayConstructor,{token.range.begin,previous().range.end},"ARRAY",{}, {});
    value.query=query;
    return node(std::move(value));
  }
  const bool mariaDb = dialectParserTraits(context_.dialect).hasMariaDbParserRules;
  if ((nativeArray || dialectParserTraits(context_.dialect).allowsRowTupleConstructor) && at("ROW") && at("(",1)) {
    take();
    const auto groupBegin = current().range.begin;
    expect("(");
    std::vector<ExprId> fields;
    if (!eat(")")) {
      do {
        if (fields.size() >= context_.options.limits.columnsPerQuery)
          fail("row constructor field count exceeds the list limit", DiagnosticCode::ResourceLimit);
        fields.push_back(expression());
      } while (eat(","));
    expect(")");
    }
    if (cstRecorder_ && previous().range.end > groupBegin) {
      cstRecorder_->recordSpan(cst::SyntaxKind::ParenthesizedGroup, {groupBegin, previous().range.end});
    }
    if (mariaDb && fields.size() < 2) fail("MariaDB ROW requires at least two fields");
    return node(ExprKind::Row,{token.range.begin,previous().range.end},"ROW",{},std::move(fields));
  }
  if (dialectParserTraits(context_.dialect).hasH2ParserRules && h2RowFunctionAhead())
    fail("this H2 row function requires a FROM source");
  if (eat("CASE")) {
    checkCaseDepth(); DepthGuard branch(caseDepth_);
    CstSpanGuard caseGuard(*this, cst::SyntaxKind::CaseExpression, token.range.begin);
    return caseExpression(token.range.begin);
  }
  if (at("EXISTS") && at("(",1)) {
    take();
    const auto groupBegin = current().range.begin;
    expect("(");
    const auto query = nestedQuery();
    expectRecoverable(")");
    if (cstRecorder_ && previous().range.end > groupBegin) { cstRecorder_->recordSpan(cst::SyntaxKind::SubqueryExpression, {groupBegin, previous().range.end}); cstRecorder_->recordSpan(cst::SyntaxKind::ExistsExpr, {token.range.begin, previous().range.end}); }
    auto e = makeExpr(ExprKind::Exists, {token.range.begin, previous().range.end}, "", {}, {});
    e.query = query;
    return node(std::move(e));
  }
  if (eat("(")) {
    const auto groupBegin = previous().range.begin;
    const bool specSubquery = at("(") &&
        probeSpeculative(SpeculativeForkKind::RowVsSubqueryParen).matched;
    if (at("SELECT") || at("WITH") || mysqlParenthesizedScalarQueryAhead() || (dialectParserTraits(context_.dialect).hasH2ParserRules && (tableQueryAhead() || specSubquery)) || ((dialectParserTraits(context_.dialect).hasMariaDbParserRules || context_.options.extension == SqlExtension::DuckDb || dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite)) && valuesQueryAhead()) || (specSubquery && (context_.options.extension == SqlExtension::DuckDb || (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isOracle && [&]{ int d = 0; for (std::size_t k = 0; cursor_ + k < tokens_.size(); ++k) { if (at("(", k)) ++d; else if (at(")", k)) { if (d == 0) break; --d; } else if (d == 0 && (at("UNION", k) || at("INTERSECT", k) || at("EXCEPT", k) || at("MINUS", k))) return true; } return false; }())))) {
      const auto query = nestedQuery();
    expectRecoverable(")");
      auto e = makeExpr(ExprKind::Subquery,
             {token.range.begin, previous().range.end},
             "",
             {},
             {});
      e.query = query;
      if (cstRecorder_ && previous().range.end > groupBegin) cstRecorder_->recordSpan(cst::SyntaxKind::SubqueryExpression, {groupBegin, previous().range.end});
      return node(std::move(e));
    }
    auto inner = expression();
    if (eat(",")) {
      std::vector<ExprId> row{inner};
      if (!(context_.options.extension == SqlExtension::CockroachDb && at(")"))) do {
        row.push_back(expression());
      } while (eat(","));
    expectRecoverable(")");
      if (cstRecorder_ && previous().range.end > groupBegin) cstRecorder_->recordSpan(cst::SyntaxKind::RowExpr, {groupBegin, previous().range.end});
      return node(ExprKind::Row,
                   {token.range.begin, previous().range.end},
                   "",
                   {},
                   std::move(row));
    }
    if (context_.options.extension == SqlExtension::ClickHouse && eat("AS")) (void)namePart(true);
    expectRecoverable(")");
    if (cstRecorder_ && previous().range.end > groupBegin) cstRecorder_->recordSpan(cst::SyntaxKind::ParenthesizedGroup, {groupBegin, previous().range.end});
    return inner;
  }
  if(intervalAhead())return intervalExpression();
  if(at("EXTRACT") && at("(",1))return extractExpression();
  if(typedLiteralAhead())return typedLiteral();
  if (eat("CAST")) {
    expect("(");
    if (mysqlIndexCast_ && token.range.begin == mysqlIndexCast_->begin && completionNameAhead())
      nameCompletionProbe_->mysqlIndexCastInput = true;
    auto base = expression();
    if (dmlGrammar().mysql) {
      if (at("AT")) return mySqlUtcCast(base, token.range.begin);
      if (completionNameAhead()) {
        if (featureStatus(context_.dialect, context_.options, SqlFeature::MySqlUtcCast) == FeatureStatus::Available)
          nameCompletionProbe_->keywords = {"AS", "AT TIME ZONE"};
        else if (mysqlIndexCast_ && token.range.begin == mysqlIndexCast_->begin)
          nameCompletionProbe_->keywords = {"AS"};
      }
    }
    expect("AS");
    return castType(base, token.range.begin, true);
  }
  if (eat("*"))
    return postfix(node(ExprKind::Star, token.range, "", {}, {}));
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Firebird) && context_.names.firebirdPsql && eat(":")) {
    auto name = qualifiedName();
    if (name.size() > 2) fail("Firebird PSQL variable needs a name or one cursor field");
    const SourceRange range{token.range.begin, name.back().range.end};
    return node(ExprKind::Parameter, range, std::string(context_.source.slice(range)), std::move(name), {});
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Firebird) && context_.names.firebirdPsql &&
      token.kind == TokenKind::Parameter)
    fail("use a named PSQL variable in the Firebird module body");
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) &&
      context_.names.damengTrigger != DamengTriggerContext::None &&
      token.kind == TokenKind::Parameter && !token.value.empty() && token.value.front() == ':') {
    take();
    expect(".");
    QualifiedName rowField{{token.value, false, token.range}, namePart(true)};
    const auto end = rowField.back().range.end;
    return node(ExprKind::Parameter, {token.range.begin, end}, token.value, std::move(rowField), {});
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) &&
      context_.names.damengTrigger != DamengTriggerContext::None &&
      token.kind == TokenKind::Symbol && token.value == ":" &&
      cursor_ + 2 < tokens_.size() &&
      (tokens_[cursor_ + 1].kind == TokenKind::Word || tokens_[cursor_ + 1].kind == TokenKind::Identifier) &&
      at(".", 2)) {
    const auto colonBegin = token.range.begin;
    take();
    const Token aliasTok = take();
    expect(".");
    const std::string aliasName = ":" + aliasTok.value;
    QualifiedName rowField{{aliasName, false, {colonBegin, aliasTok.range.end}}, namePart(true)};
    const auto end = rowField.back().range.end;
    return node(ExprKind::Parameter, {colonBegin, end}, aliasName, std::move(rowField), {});
  }
  if (token.kind == TokenKind::Number || token.kind == TokenKind::String ||
      token.kind == TokenKind::Parameter || token.kind == TokenKind::Variable) {
    take();
    if (dialectParserTraits(context_.dialect).supportsMySqlOrMariaDbBinary && context_.options.extension == SqlExtension::None &&
        token.kind == TokenKind::Variable && detail::isMySqlCanonicalUserVariable(token.value) && eat(":=")) {
      // MySQL parses this at a user-variable reference, then reads a full
      // expression on its right, even inside another operator's operand.
      const auto assigned = expression();
      requireScalar(assigned);
      if (astExpr(assigned).kind == ExprKind::Default)
        fail("a MySQL user variable requires an expression value");
      return node(ExprKind::MySqlUserVariableAssignment,
                  {token.range.begin, previous().range.end}, std::move(token.value), {}, {assigned});
    }
    auto kind = token.kind == TokenKind::Number ? ExprKind::Number : token.kind == TokenKind::String ? ExprKind::String : token.kind == TokenKind::Variable ? ExprKind::Variable : ExprKind::Parameter;
    return node(kind, token.range, std::move(token.value), {}, {});
  }
  if (eat("NULL")) return node(ExprKind::Null, token.range, "", {}, {});
  if (dialectParserTraits(context_.dialect).hasH2ParserRules && eat("UNKNOWN")) {
    // H2 exposes UNKNOWN as a typed boolean NULL. Preserve its type even if
    // the target has no standalone UNKNOWN literal.
    ModelExpression null;
    null.origin = token.range;
    const auto value = node(std::move(null));
    BasicTypeSpec<std::vector<std::string>> type;
    type.origin = token.range;
    pushTypeName(type, context_.dialect, "BOOLEAN", false);
    auto result = makeExpr(ExprKind::Cast, token.range, {}, typeNameAsQualified(type), {value});
    result.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
    return node(std::move(result));
  }
  if ((at("TRUE") || at("FALSE")) && dialectParserTraits(context_.dialect).parsesBooleanKeywordLiterals) {
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) &&
        context_.names.environment == SemanticEnvironment::Sql)
      fail("boolean literals require version/type support not enabled in this "
           "frontend",
           DiagnosticCode::UnsupportedSyntax);
    take();
    return node(ExprKind::Boolean, token.range, asciiUpper(token.value), {}, {});
  }
  const bool openGaussValues = openGaussConflict_ && at("VALUES");
  if ((openGaussValues || (damengDuplicateKey_ && at("VALUES")) || (dmlGrammar().mysql && (at("VALUES") || at("DEFAULT")))) && at("(", 1)) {
    auto part = take();
    expect("(");
    if (openGaussValues) noteTableColumn(openGaussConflict_->target);
    auto arg = namePart();
    expect(")");
    auto id = node(ExprKind::Name, arg.range, "", {arg}, {});
    auto call = makeExpr(ExprKind::Call,
         {part.range.begin, previous().range.end},
         "",
         {{asciiUpper(part.value), false, part.range}},
         {id});
    if (openGaussValues) call.postgresMut().openGaussIncomingValue = true;
    const auto result = node(std::move(call));
    if (openGaussValues) openGaussConflict_->values.push_back(result);
    return result;
  }
  if (current().kind == TokenKind::Word && !at("(", 1)) {
    const auto word = asciiUpper(current().value);
    if ((dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) || dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer)) &&
        word=="USER") {
      const auto part=take();
      return node(ExprKind::Call,part.range,"KEYWORD",{{word,false,part.range}}, {});
    }
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && word=="CURRENT_TIME")
      fail("SQL Server does not have a bare CURRENT_TIME expression in this parser profile");
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && (word=="IDENTITYCOL" || word=="ROWGUIDCOL"))
      fail("SQL Server implicit identity/rowguid column references require attribute binding",DiagnosticCode::UnsupportedSyntax);
    if ((dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) &&
         (word == "CURRENT_CATALOG" || word == "CURRENT_ROLE" || word == "CURRENT_SCHEMA")) ||
        (dialectParserTraits(context_.dialect).hasMonetDbParserRules && word == "CURRENT_SCHEMA")) {
      const auto part=take();
      return node(ExprKind::Call,part.range,"KEYWORD",{{word,false,part.range}}, {});
    }
    // UTC keyword forms permit omitted parentheses. CURDATE/CURTIME/NOW
    // also occur in native productions, but their function-name lexer tokens
    // require parentheses; bare spellings must remain column references.
    if (dmlGrammar().mysql && !at(".",1) &&
        (word=="UTC_DATE" || word=="UTC_TIME" || word=="UTC_TIMESTAMP")) {
      const auto part=take();
      return node(ExprKind::Call,part.range,"",
                   {{word,false,part.range}}, {});
    }
    if (timeOrSessionValue(context_.dialect, word, ddlGrammar().oracle, at(".", 1))) {
      const auto token = take();
      return node(ExprKind::Call,
                   token.range,
                   "KEYWORD",
                   {{word, false, token.range}},
                   {});
    }
  }
  if (dmlGrammar().mysql && (at("DATABASE") || at("SCHEMA")) && at("(", 1)) {
    const auto function = take();
    expect("(");
    expect(")");
    return node(ExprKind::Call, {function.range.begin, previous().range.end}, "",
                 {{function.value, false, function.range}}, {});
  }
  if (dmlGrammar().mysql && at("INSERT") && !at("(",1))
    fail("INSERT string function requires an opening parenthesis",DiagnosticCode::ExpectedToken);
  if (dmlGrammar().mysql && at("MATCH") && at("(", 1)) {
    if (!hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::MySqlFullTextSearch))
      fail("MATCH AGAINST requires a database profile with native full-text search", DiagnosticCode::UnsupportedSyntax);
    return mySqlFullTextSearch();
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && current().kind == TokenKind::Word &&
      (at("UPDATE") || at("COLUMNS_UPDATED")) && at("(", 1)) {
    const bool columnTest = at("UPDATE");
    const auto function = take();
    expect("(");
    auto syntax = std::make_shared<SqlServerTriggerTest>();
    if (columnTest) {
      if (completionNameAhead()) nameCompletionProbe_->sqlServerTriggerColumn = true;
      const auto column = namePart();
      syntax->column = canonicalIdentifier(context_.dialect, column.text, column.quoted);
      syntax->columnOrigin = column.range;
      if (at(".") || at(","))
        fail("UPDATE requires one unqualified trigger column", DiagnosticCode::InvalidQueryShape);
    }
    expect(")");
    auto call = makeExpr(ExprKind::Call, {function.range.begin, previous().range.end}, "",
              {{asciiUpper(function.value), false, function.range}}, {});
    call.sqlServerMut().triggerTest = std::move(syntax);
    return node(std::move(call));
  }
  const bool mysqlKeywordCall=dmlGrammar().mysql && (at("TIME") || at("INSERT") || at("LEFT") || at("RIGHT") || at("ISNULL") || at("TRUNCATE")) && at("(",1);
  const bool db2KeywordCall=dialectSpecFor(context_.dialect).isFamily(DialectFamily::Db2) &&
      (at("TIME") || at("DATE") || at("TIMESTAMP")) && at("(",1);
  const auto redshiftFunction = redshift && current().kind == TokenKind::Word && at("(", 1)
      ? builtinOperator(context_.model.sourceProfile(), {asciiUpper(current().value)}, {}, 0) : std::nullopt;
  const bool redshiftNativeCall = redshiftFunction && redshiftFunction->nativeProfile == SqlExtension::Redshift;
  const bool postgresFunction=dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) &&
      (functionNameToken() || redshiftNativeCall || (context_.options.extension == SqlExtension::DuckDb && at("CURRENT_CATALOG"))) && at("(",1);
  const bool sqlServerKeywordFunction=dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && current().kind==TokenKind::Word &&
      !nameToken() && functionNameToken() && at("(",1);
  const bool postgresSpecial=dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && !redshiftNativeCall && nameToken() &&
      !functionNameToken() && at("(",1) && current().kind==TokenKind::Word;
  const bool oracleKeywordCall = dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && at("(", 1) &&
      (at("MOD") || (context_.options.extension == SqlExtension::Dameng && at("ISNULL")));
  if (nameToken() || mysqlKeywordCall || db2KeywordCall || postgresFunction || sqlServerKeywordFunction || oracleKeywordCall) {
    QualifiedName name;
    if(sqlServerKeywordFunction || oracleKeywordCall) {
      const auto part=take();
      name.push_back({part.value,false,part.range});
    }
    else if(mysqlKeywordCall || db2KeywordCall) {const auto part=take();name.push_back({asciiUpper(part.value),false,part.range});}
    else if (postgresFunction && !nameToken()) name.push_back(namePart(true));
    else name=qualifiedName(true, NameCompletionKind::None, true);
    if (isDorisGrammar(context_.options.extension) && name.size() > 4 &&
        (at("(") || (!name.back().quoted && name.back().text == "*")))
      fail("Doris 的扩展限定名仅适用于 STRUCT 列的字段访问", DiagnosticCode::UnsupportedSyntax);
    if (context_.options.extension == SqlExtension::ClickHouse && name.size() > 4 &&
        (at("(") || (!name.back().quoted && name.back().text == "*")))
      fail("extended ClickHouse qualification is only supported for field paths", DiagnosticCode::UnsupportedSyntax);
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && at("@") &&
        (context_.options.extension == SqlExtension::None || context_.options.extension == SqlExtension::Dameng)) {
      const auto &member = name.back();
      const auto value = canonicalIdentifier(context_.dialect, member.text, member.quoted);
      if (context_.options.extension == SqlExtension::Dameng || name.size() < 2 || !isOracleSequenceMember(value)) {
        std::vector<ExprId> operands;
        auto link = oracleRemoteInvocation(name, operands, false);
        auto remote = makeExpr(ExprKind::OracleRemoteCall, {token.range.begin, previous().range.end}, {}, std::move(name), std::move(operands));
        remote.oracleMut().routineLink = std::move(link);
        return node(std::move(remote));
      }
      if (name.size() > 3) fail("an Oracle sequence accepts only a schema qualifier");
      name.pop_back();
      const auto rawLink = oracleQualifiedLinkSuffix();
      auto link = std::make_shared<std::vector<std::string>>();
      link->reserve(rawLink.size());
      for (const auto &p : rawLink) link->push_back(canonicalIdentifier(context_.dialect, p.text, p.quoted));
      auto sequence = makeExpr(ExprKind::OracleSequenceValue, {token.range.begin, previous().range.end}, value, std::move(name), {});
      sequence.oracleMut().sequenceDatabaseLink = std::move(link);
      return node(std::move(sequence));
    }
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && at("%") &&
        context_.names.environment != SemanticEnvironment::Sql) {
      if (name.size() != 1)
        fail("qualified cursor attributes require a qualified cursor binding",
             DiagnosticCode::UnsupportedSyntax);
      take();
      const auto owner = canonicalIdentifier(context_.dialect,
          name.front().text, name.front().quoted);
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->oracleCursorForAttribute = owner;
      if (at("BULK_ROWCOUNT") || at("BULK_EXCEPTIONS")) {
        const auto bulk = take();
        if (owner != "SQL" || context_.options.extension != SqlExtension::None) {
          failAt(DiagnosticCode::InvalidQueryShape, bulk.range,
                          "bulk cursor attributes belong to the native Oracle implicit SQL cursor");
        }
        std::vector<ExprId> operands;
        const bool exceptions = asciiUpper(bulk.value) == "BULK_EXCEPTIONS";
        std::string attribute = exceptions ? "BULK_EXCEPTIONS" : "BULK_ROWCOUNT";
        if (!exceptions || at("(")) {
          expect("(");
          operands.push_back(expression());
    expect(")");
        }
        if (exceptions) {
          expect(".");
          const bool count = operands.empty();
          if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
            auto &members = nameCompletionProbe_->oracleBulkAttributeMembers;
            if (count) members.emplace_back("COUNT");
            else members.assign(std::begin(oracleBulkExceptionFields), std::end(oracleBulkExceptionFields));
          }
          const bool quoted = current().kind == TokenKind::Identifier;
          const auto member = canonicalIdentifier(context_.dialect, current().value, quoted);
          if ((!quoted && current().kind != TokenKind::Word) || (count ? member != "COUNT" :
              std::find(std::begin(oracleBulkExceptionFields), std::end(oracleBulkExceptionFields), member) ==
                  std::end(oracleBulkExceptionFields)))
            fail(count ? "expected COUNT after SQL%BULK_EXCEPTIONS" :
                         "expected ERROR_INDEX or ERROR_CODE after a bulk exception subscript");
          take();
          attribute += "." + member;
          if (count && eat("(")) expect(")");
        }
        return node(ExprKind::OracleCursorAttribute, {token.range.begin, previous().range.end},
                     std::move(attribute), std::move(name), std::move(operands));
      }
      if (current().kind != TokenKind::Word || !isOracleCursorAttribute(asciiUpper(current().value)))
        fail("expected FOUND, ISOPEN, NOTFOUND or ROWCOUNT after the cursor's %");
      const auto attribute = take();
      return node(ExprKind::OracleCursorAttribute, {token.range.begin, attribute.range.end},
                   asciiUpper(attribute.value), std::move(name), {});
    }
    if (eat("(")) {
      if ((dialectParserTraits(context_.dialect).hasSnowflakeParserRules || context_.options.extension == SqlExtension::MariaDbOracle || context_.options.extension == SqlExtension::Dameng) && at("+") && at(")", 1)) { take(); take(); return node(ExprKind::Name, {token.range.begin, previous().range.end}, {}, std::move(name), {}); }
      const auto argsBegin = previous().range.begin;
      if (const auto *type = oracleAssociativeType(name))
        return oracleAssociativeExpression(std::move(name), token.range.begin, *type);
      if (postgresSpecial) {
        const auto word=asciiUpper(name.front().text);
        static const std::unordered_set<std::string> calls={"COALESCE","NULLIF","GREATEST","LEAST","GROUPING","SUBSTRING","TRIM"};
        if (word == "NORMALIZE" || word == "OVERLAY" || word == "POSITION" || word == "JSON_ARRAYAGG" || word == "JSON_OBJECTAGG" || word == "JSON_OBJECT" || word == "JSON_ARRAY") return postgresKeywordFunction(std::move(name), token.range.begin, word);
        if (!calls.count(word)) fail("this PostgreSQL keyword function requires a specialized expression grammar",DiagnosticCode::UnsupportedSyntax);
      } else if (lexerDialectTraits(context_.dialect).isSparkSql && name.size() == 1 && !name.front().quoted && asciiUpper(name.front().text) == "OVERLAY") return postgresKeywordFunction(std::move(name), token.range.begin, "OVERLAY");
      if (!name.back().quoted && name.back().text == "*")
        fail("wildcard cannot be called");
      if (name.size() == 1 && !name.front().quoted &&
          asciiUpper(name.front().text) == "TRIM" &&
          hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::StandardTrim))
        return sqlTrim(token.range.begin);
      if (((syntaxDialectTraits(context_.dialect).isMySql && (context_.options.extension == SqlExtension::None || isOlapExtension(context_.options.extension))) || dialectParserTraits(context_.dialect).hasH2ParserRules) && name.size() == 1 && !name.front().quoted && asciiUpper(name.front().text) == "GROUP_CONCAT") return mysqlOrderedAggregate(std::move(name), token.range.begin, false);
      if (dialectParserTraits(context_.dialect).supportsMySqlOrMariaDbBinary && context_.options.extension == SqlExtension::None &&
          name.size() == 1 && !name.front().quoted &&
          asciiUpper(name.front().text) == "CONVERT") {
        const auto base = expression();
        if (astExpr(base).kind == ExprKind::Star)
          fail("CONVERT requires a scalar expression");
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"USING"};
        if (eat("USING")) return mySqlCharsetConversion(base, token.range.begin, {});
        expect(",");
        const auto &types = mysqlCastTypeNames();
        if (current().kind != TokenKind::Word ||
            std::find(types.begin(), types.end(), asciiUpper(current().value)) == types.end())
          fail("expected a MySQL CONVERT target type", DiagnosticCode::ExpectedToken, "cast type");
        return castType(base, token.range.begin, true);
      }
      if (dialectParserTraits(context_.dialect).supportsMySqlOrMariaDbBinary &&
          name.size() == 1 && !name.front().quoted) {
        const auto spelling = asciiUpper(name.front().text);
        if (mySqlJsonAggregate({context_.dialect, context_.options.extension}, spelling)) {
          if (!mySqlJsonAggregateAvailable(context_.dialect, context_.options))
            fail(spelling + " is unavailable in the selected database version", DiagnosticCode::UnsupportedVersion);
          if (dialectParserTraits(context_.dialect).hasMariaDbParserRules && spelling == "JSON_ARRAYAGG")
            return mysqlOrderedAggregate(std::move(name), token.range.begin, true);
        }
        if (const auto *fn = mySqlJsonFunction({context_.dialect, context_.options.extension}, spelling))
          return mySqlJsonCall(std::move(name), token.range.begin, *fn);
      }
      if (dialectParserTraits(context_.dialect).supportsColonAssign && context_.options.extension == SqlExtension::None &&
          name.size() == 1 && !name.front().quoted &&
          asciiUpper(name.front().text) == "JSON_VALUE")
        return mySqlJsonValue(std::move(name), token.range.begin);
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && name.size() == 1 && !name.front().quoted &&
          asciiUpper(name.front().text) == "LISTAGG")
        return oracleListAgg(std::move(name), token.range.begin);
      if (dialectParserTraits(context_.dialect).supportsColonAssign && context_.options.extension == SqlExtension::None &&
          name.size() == 1 && !name.front().quoted && (at("*") || at("ALL") || at("DISTINCT")) &&
          extremumName(asciiUpper(name.front().text)))
        fail("GREATEST and LEAST require a list of scalar values");
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && name.size()==1 && !name.front().quoted) {
        const auto function=asciiUpper(name.front().text);
        if (extremumName(function) && context_.options.extension == SqlExtension::None) {
          if (!context_.options.sqlServerAtLeast(16))
            fail(function + " requires SQL Server 2022 or later", DiagnosticCode::UnsupportedVersion);
          if (at("DISTINCT") || at("ALL") || at("*"))
            fail(function + " requires a list of scalar values");
        }
        if (function == "CHOOSE" && context_.options.extension == SqlExtension::None) {
          if (!context_.options.sqlServerAtLeast(11))
            fail("CHOOSE requires SQL Server 2012 or later", DiagnosticCode::UnsupportedVersion);
          if (at("DISTINCT") || at("ALL") || at("*"))
            fail("CHOOSE requires a scalar index and a list of values");
        }
        if (function == "IIF" && context_.options.extension == SqlExtension::None) {
          if (!context_.options.sqlServerAtLeast(11))
            fail("IIF requires SQL Server 2012 or later", DiagnosticCode::UnsupportedVersion);
          checkCaseDepth();
          DepthGuard branch(caseDepth_);
          std::vector<ExprId> terms;
          for (unsigned i = 0; i < 3; ++i) {
            if (i) expect(",");
            terms.push_back(expression());
          }
    expect(")");
          // Retain the source spelling for the change report. A searched CASE
          // already models the false branch for both FALSE and UNKNOWN.
          auto result = makeExpr(ExprKind::Case, {token.range.begin, previous().range.end}, "searched", std::move(name), std::move(terms));
          return node(std::move(result));
        }
        if (function == "STRING_AGG") return sqlServerStringAgg(std::move(name), token.range.begin);
        if (function=="CONTAINS" || function=="FREETEXT")
          return sqlServerFullTextPredicate(std::move(name), token.range.begin);
        if (context_.options.extension == SqlExtension::None)
          if (const auto *scalar = sqlServerJsonScalar(function))
            return sqlServerJsonScalarCall(std::move(name), token.range.begin, *scalar);
        if (const auto json = sqlServerJsonSyntax(function))
          return sqlServerJsonConstructor(std::move(name), token.range.begin, *json);
        if (function=="CONVERT" || function=="TRY_CONVERT" || function=="TRY_CAST")
          return sqlServerConversion(function,token.range.begin);
        if (function=="AI_GENERATE_EMBEDDINGS")
          fail("this SQL Server function requires a specialized grammar not implemented yet",DiagnosticCode::UnsupportedSyntax);
      }
      std::vector<ExprId> args;
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && context_.options.extension == SqlExtension::None &&
          name.size() == 1 && !name.front().quoted && (at("DISTINCT") || at("ALL")) &&
          asciiUpper(name.front().text) == "LNNVL")
        fail("LNNVL expects a condition without an aggregate quantifier");
      const bool distinct = eat("DISTINCT") || (dmlGrammar().mysql && eat("DISTINCTROW"));
      if (distinct && at("ALL")) {
        if (name.size()!=1 || name.front().quoted ||
            !builtinAcceptsDistinctAll(context_.dialect,name.front().text))
          fail("DISTINCT ALL is unavailable for this function/dialect");
        take();
      }
      const bool all=!distinct && eat("ALL");
      if (sqlServerKeywordFunction && (distinct || all))
        fail("this SQL Server keyword function has no aggregate quantifier production");
      if (all && (at("DISTINCT") || at("DISTINCTROW")))
        fail("function quantifier cannot combine DISTINCT and ALL");
      const auto nativeName=name.size()==1 && !name.front().quoted?
          asciiUpper(name.front().text):std::string{};
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && (distinct || all || at("*"))) {
        const DialectProfile profile{context_.dialect, context_.options.extension};
        if ((profile.extension == SqlExtension::None || profile.extension == SqlExtension::Dameng) &&
            (extremumName(profile, nativeName) || detail::isOracleNullFunction(profile, nativeName)))
          fail(nativeName + " requires positional scalar arguments");
      }
      const auto firstArgumentToken = cursor_;
      const bool nativeWindow=dmlGrammar().mysql &&
          (nativeName=="NTILE" || nativeName=="NTH_VALUE" || nativeName=="LAG" || nativeName=="LEAD");
      if (nativeWindow && (distinct || all)) fail("this window function has no aggregate quantifier production");
      struct LambdaVisibility {
        std::size_t &active;
        std::size_t original;
        ~LambdaVisibility() { active = original; }
      } visibility{lambdaVisibleFrom_, lambdaVisibleFrom_};
      const bool arrayLambda = context_.options.extension == SqlExtension::ClickHouse &&
          name.size() == 1 && !name.front().quoted &&
          detail::isClickHouseArrayFunction(name.front().text) && clickHouseLambdaAhead();
      if (context_.options.extension == SqlExtension::DuckDb && !lambdaScopes_.empty() && !name.empty()) {
        const auto &function = name.back().text;
        for (std::size_t count : {0u, 1u, 2u}) {
          const auto builtin = builtinOperator(referenceEngineDialect(CoreReferenceEngine::Postgres), {function}, {false}, count);
          if (builtin && builtin->kind == RoutineKind::Aggregate) {
            lambdaVisibleFrom_ = lambdaScopes_.size();
            break;
          }
        }
      }
      std::shared_ptr<AggregateInputOrder> aggregateOrder;
      std::optional<WindowNullTreatmentSyntax> innerNullTreatment;
      std::vector<ExprId> orderKeys;
      if (!eat(")")) {
        const bool oracleInnerWindow = (!distinct && !all && ((dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && context_.options.extension == SqlExtension::None && (nativeName == "FIRST_VALUE" || nativeName == "LAST_VALUE")) ||
            ((dialectParserTraits(context_.dialect).hasSnowflakeParserRules || lexerDialectTraits(context_.dialect).isSparkSql) && (nativeName == "FIRST_VALUE" || nativeName == "LAST_VALUE" || nativeName == "FIRST" || nativeName == "LAST")) ||
            ((context_.options.extension == SqlExtension::DuckDb || context_.options.extension == SqlExtension::Redshift || context_.options.extension == SqlExtension::StarRocks) && (nativeName == "FIRST_VALUE" || nativeName == "LAST_VALUE" || nativeName == "NTH_VALUE" || nativeName == "LEAD" || nativeName == "LAG")))) || (context_.options.extension == SqlExtension::BigQuery && (nativeName == "FIRST_VALUE" || nativeName == "LAST_VALUE" || nativeName == "NTH_VALUE" || nativeName == "LEAD" || nativeName == "LAG" || nativeName == "ARRAY_AGG" || nativeName == "ANY_VALUE" || nativeName == "STRING_AGG" || nativeName == "PERCENTILE_CONT" || nativeName == "PERCENTILE_DISC" || nativeName == "SUM" || nativeName == "AVG" || nativeName == "MIN" || nativeName == "MAX" || nativeName == "COUNT"));
        struct WindowValueArgument {
          bool &active;
          bool original;
          ~WindowValueArgument() { active = original; }
        } windowArgument{oracleWindowValueArgument_, oracleWindowValueArgument_};
        oracleWindowValueArgument_ |= oracleInnerWindow;
        std::unordered_set<std::string> namedArguments;
        const bool postgresSubstring = postgresSpecial && (usesCoreSqlGrammar(context_.options.extension) || context_.options.extension == SqlExtension::OpenGauss) &&
                                       nativeName == "SUBSTRING" && !distinct && !all;
        bool argRecovered = false;
        const auto parseNextArg = [&](bool firstArg) {
          const auto argBegin = current().range.begin;
          if (!firstArg || !arrayLambda) {
            if (auto err = recoverMissingExpression(argBegin, /*stopAtComma=*/true, /*stopAtCloseParen=*/true)) {
              argRecovered = true;
              args.push_back(*err);
              return;
            }
          }
    try {
            if (firstArg && arrayLambda) { if (all || distinct) fail("an array lambda does not allow an aggregate quantifier"); args.push_back(lambdaExpression()); }
            else { args.push_back(callArgument(name, args.size(), namedArguments, false)); if (context_.options.extension == SqlExtension::ClickHouse && eat("AS")) (void)namePart(true); if ((context_.options.extension == SqlExtension::StarRocks || context_.options.extension == SqlExtension::BigQuery) && (at("IGNORE") || at("RESPECT")) && at("NULLS", 1)) { take(); take(); } }
          } catch (const ParseFailure &) {
            if (!recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
            argRecovered = true;
            args.push_back(makeErrorExpr({argBegin, current().range.begin}));
            syncInsideParens(/*stopAtComma=*/true);
          }
        };
        {
          struct RestoreSubstringDepth {
            std::size_t &depth;
            std::size_t original;
            ~RestoreSubstringDepth() { depth = original; }
          } restore{postgresSubstringInputDepth_, postgresSubstringInputDepth_};
          if (postgresSubstring) postgresSubstringInputDepth_ = depth_ + 1;
          parseNextArg(true);
        }
        if (!argRecovered && postgresSubstring && namedArguments.empty()) {
          if (completionNameAhead()) nameCompletionProbe_->keywords = {"FROM", "FOR", "SIMILAR"};
          if (at("FROM") || at("FOR") || at("SIMILAR")) {
            std::string form;
            if (eat("SIMILAR")) {
              form = "SIMILAR";
              args.push_back(expression());
              if (completionNameAhead()) nameCompletionProbe_->keywords = {"ESCAPE"};
              expect("ESCAPE");
              args.push_back(expression());
            } else {
              ExprId start = 0, count = 0;
              if (eat("FROM")) {
                start = expression();
                if (completionNameAhead()) nameCompletionProbe_->keywords = {"FOR"};
                if (eat("FOR")) count = expression();
              } else {
                expect("FOR");
                count = expression();
                if (completionNameAhead()) nameCompletionProbe_->keywords = {"FROM"};
                if (eat("FROM")) start = expression();
              }
              form = start && count ? "FROM FOR" : start ? "FROM" : "FOR";
              if (start) args.push_back(start);
              if (count) args.push_back(count);
            }
            for (const auto argument : args) requireScalar(argument);
    expect(")"); if (cstRecorder_ && previous().range.end > token.range.begin) { if (previous().range.end > argsBegin) cstRecorder_->recordSpan(cst::SyntaxKind::ArgumentList, {argsBegin, previous().range.end}); cstRecorder_->recordSpan(cst::SyntaxKind::FunctionCall, {token.range.begin, previous().range.end}); }
            return node(ExprKind::PostgresSubstring, {token.range.begin, previous().range.end},
                         std::move(form), std::move(name), std::move(args));
          }
        }
        while (eat(",")) {
          if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Db2) && db2WindowNullArgument(nativeName, args.size())) {
            // This is part of the OLAP production, not a routine overload.
            // Leave ordinary function arguments intact outside an OVER call.
            noteWindowModifiers({"'IGNORE NULLS'", "'RESPECT NULLS'"});
            if (current().kind == TokenKind::String && at(")", 1) &&
                (at("OVER", 2) || windowProbeHere(2) || at("IGNORE", 2) || at("RESPECT", 2))) {
              const auto policy = asciiUpper(current().value);
              if (policy != "IGNORE NULLS" && policy != "RESPECT NULLS")
                fail("Db2 OLAP null treatment must be 'IGNORE NULLS' or 'RESPECT NULLS'",
                     DiagnosticCode::InvalidQueryShape);
              innerNullTreatment = WindowNullTreatmentSyntax{
                  policy == "IGNORE NULLS" ? WindowNullTreatment::Ignore : WindowNullTreatment::Respect,
                  take().range, true};
              break;
            }
          }
          parseNextArg(false);
        }
        if (argRecovered) {
          eat(")");
          if (cstRecorder_ && previous().range.end > token.range.begin) {
            if (previous().range.end > argsBegin) {
              cstRecorder_->recordSpan(cst::SyntaxKind::ArgumentList,
                                       {argsBegin, previous().range.end});
            }
            cstRecorder_->recordSpan(cst::SyntaxKind::FunctionCall,
                                     {token.range.begin, previous().range.end});
          }
          auto call = makeExpr(ExprKind::Call, {token.range.begin, previous().range.end}, "", std::move(name), std::move(args));
          call.distinct = distinct;
          return node(std::move(call));
        }
        if (context_.options.extension == SqlExtension::BigQuery && (at("IGNORE") || at("RESPECT")) && at("NULLS", 1)) { take(); take(); } if (context_.options.extension == SqlExtension::BigQuery && eat("LIMIT")) (void)expression(); if (dialectParserTraits(context_.dialect).hasTrinoParserRules && nativeName == "LISTAGG" && eat("ON")) { expect("OVERFLOW"); if (!eat("ERROR")) { expect("TRUNCATE"); if (current().kind == TokenKind::String) take(); if (eat("WITH") || eat("WITHOUT")) expect("COUNT"); } } if ((dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) || dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) || lexerDialectTraits({context_.dialect, context_.options.extension}).isSparkSql || context_.options.extension == SqlExtension::BigQuery || dialectParserTraits(context_.dialect).hasTrinoParserRules) && eat("ORDER")) {
          expect("BY");
          if (postgresSpecial || std::any_of(args.begin(), args.end(), [&](ExprId id) {
                return astExpr(id).kind == ExprKind::Star;
              }))
            fail("this argument list cannot have aggregate ORDER BY");
          aggregateOrder = std::make_shared<AggregateInputOrder>();
          aggregateOrder->arguments = args.size();
          do {
            if (orderKeys.size() >= context_.options.limits.columnsPerQuery)
              fail("aggregate ORDER BY key limit exceeded", DiagnosticCode::ResourceLimit);
            auto order = orderItem();
            if (at("USING"))
              fail("aggregate ORDER BY USING needs an explicit operator-family model", DiagnosticCode::UnsupportedSyntax);
            orderKeys.push_back(order.expression);
            aggregateOrder->ordering.push_back({order.descending, std::move(order.nulls), order.explicitAscending});
          } while (eat(",")); if (context_.options.extension == SqlExtension::BigQuery && eat("LIMIT")) (void)expression();
        }
        if (oracleInnerWindow && !args.empty()) {
          // Oracle accepts the SQL-standard suffix and this legacy inner form.
          if (windowProbeHere()) noteWindowModifiers({"IGNORE NULLS", "RESPECT NULLS"});
          if (windowNullTreatmentAhead()) innerNullTreatment = readWindowNullTreatment();
        }
    expect(")");
        if (!namedArguments.empty() && dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) &&
            name.size() == 1 && !name.front().quoted &&
            builtinOperator({context_.dialect, context_.options.extension}, {nativeName}, {false}, args.size()))
          fail("Oracle SQL built-in functions use positional arguments");
      }
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && context_.options.extension == SqlExtension::None &&
          (nativeName == "NULLIF" || nativeName == "COALESCE" || extremumName(nativeName))) {
        // These are expression productions in PostgreSQL. A qualified or
        // quoted identifier instead denotes an ordinary routine.
        if (distinct || all || aggregateOrder)
          fail("PostgreSQL " + nativeName + " does not accept aggregate modifiers");
        for (const auto id : args) {
          auto &argument = astExprMut(id);
          if ((argument.kind == ExprKind::Star && argument.name.size() < 2) ||
              argument.kind == ExprKind::NamedArgument)
            fail("PostgreSQL " + nativeName + " requires positional expressions");
          // A qualified wildcard here denotes the composite row itself,
          // not an expanded projection or COUNT(*).
          if (argument.kind == ExprKind::Star) argument.value = "POSTGRES_WHOLE_ROW";
        }
        if (args.empty() || (nativeName == "NULLIF" && args.size() != 2))
          fail("invalid PostgreSQL " + nativeName + " argument count");
      }
      if (const auto date = dateFunctionSyntax({context_.dialect, context_.options.extension}, nativeName)) {
        if (date->sqlServerSince && !context_.options.sqlServerAtLeast(date->sqlServerSince)) {
          failAt(DiagnosticCode::UnsupportedVersion, name.front().range,
                          nativeName + " requires SQL Server major version " + std::to_string(date->sqlServerSince));
        }
        if (args.size() < date->minArgs || args.size() > date->maxArgs) {
          failAt(DiagnosticCode::ExpectedToken, name.front().range,
                          nativeName + (date->minArgs != date->maxArgs ? " expects two or three arguments" :
                                        date->maxArgs == 2 ? " expects two arguments" : " expects three arguments"));
        }
        if (distinct || all || aggregateOrder) fail(nativeName + " requires positional scalar arguments");
        for (const auto arg : args) {
          const auto kind = astExpr(arg).kind;
          if (kind == ExprKind::NamedArgument || kind == ExprKind::Star)
            fail(nativeName + " requires positional scalar arguments");
          requireScalar(arg);
        }
        // DM8 DATE_PART(date, 'unit') is date-first. Decide by the
        // second operand before reclassifying a possible column named DD.
        if (date->units == DateFunctionSyntax::Units::Dameng && nativeName == "DATE_PART" &&
            astExpr(args.back()).kind == ExprKind::String) {
          auto &unit = astExprMut(args.back());
          const auto spelling = asciiUpper(unit.value);
          if (!date->acceptsPart(nativeName, spelling)) {
            failAt(DiagnosticCode::ExpectedToken, unit.origin,
                            "DATE_PART requires a quoted DM8 date part as its second argument", "date part");
          }
          unit = makeExpr(ExprKind::DatePart, unit.origin, spelling, {}, {}); if (cstRecorder_ && unit.origin.end > unit.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::DatePartExpr, unit.origin);
        } else if (date->usesPart(args.size())) {
          auto &unit = astExprMut(args.front());
          const auto &first = tokens_[firstArgumentToken];
          const auto spelling = asciiUpper(first.value);
          if (first.kind != TokenKind::Word || unit.kind != ExprKind::Name ||
              first.range.end != unit.origin.end || !date->acceptsPart(nativeName, spelling)) {
            failAt(DiagnosticCode::ExpectedToken, unit.origin,
                            nativeName + " requires a supported " + std::string(date->label()) +
                            " date part as its first argument", "date part");
          }
          unit = makeExpr(ExprKind::DatePart, first.range, spelling, {}, {}); if (cstRecorder_ && first.range.end > first.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::DatePartExpr, first.range);
        }
      }
      if (sqlServerKeywordFunction &&
          ((nativeName=="COALESCE" && args.size()<2) || (nativeName=="NULLIF" && args.size()!=2)))
        fail("SQL Server COALESCE/NULLIF argument list does not match its keyword production");
      if (nativeWindow &&
          ((nativeName=="NTILE" && args.size()!=1) || (nativeName=="NTH_VALUE" && args.size()!=2) ||
           ((nativeName=="LAG" || nativeName=="LEAD") && (args.empty() ||
            (!dialectParserTraits(context_.dialect).allowsLagLeadThreeArgs && args.size()>2) ||
            (!dialectParserTraits(context_.dialect).allowsLagLeadUnboundedArgs && dialectParserTraits(context_.dialect).allowsLagLeadThreeArgs && args.size()>3)))))
        fail("window argument list does not match this dialect's native production");
      const bool snowflakeObjectConstructor = dialectParserTraits(context_.dialect).hasSnowflakeParserRules &&
          (nativeName == "OBJECT_CONSTRUCT" || nativeName == "OBJECT_CONSTRUCT_KEEP_NULL");
      for (auto arg : args)
        if (const auto &argument = astExpr(arg);
            argument.kind == ExprKind::Star && argument.value != "POSTGRES_WHOLE_ROW" &&
            !(postgresReturning_ && !argument.name.empty()) && !(dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && !argument.name.empty()) &&
            (distinct || args.size() != 1 || (!argument.name.empty() && !snowflakeObjectConstructor && context_.options.extension != SqlExtension::DuckDb && context_.options.extension != SqlExtension::CockroachDb)))
          fail("only a bare sole wildcard argument is supported",
               DiagnosticCode::UnsupportedSyntax);
      if (distinct && args.empty())
        fail("DISTINCT requires a function argument");
      if (all) {
        if (args.empty() && !dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite))
          fail("ALL requires a function argument");
        std::vector<std::string> spelling;
        std::vector<bool> quoted;
        for (const auto &part:name) {
          spelling.push_back(canonicalIdentifier(context_.dialect,part.text,part.quoted));
          quoted.push_back(part.quoted);
        }
        const auto op=builtinOperator(context_.model.sourceProfile(),spelling,quoted,args.size());
        if (dmlGrammar().mysql && dialectParserTraits(context_.dialect).allowsMySqlDistinctCountCheck && op && op->name=="GROUP_CONCAT")
          fail("GROUP_CONCAT has no ALL quantifier production in this dialect");
        if (dialectParserTraits(context_.dialect).hasMariaDbParserRules && op &&
            (op->name=="JSON_ARRAYAGG" || op->name=="JSON_OBJECTAGG"))
          fail("MariaDB JSON aggregates do not have an ALL quantifier production");
        if (!dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && !dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) &&
            (!op || op->kind!=RoutineKind::Aggregate))
          fail("ALL on this function requires a dialect-specific signature",DiagnosticCode::UnsupportedSyntax);
        for (const auto arg:args)
          if (astExpr(arg).kind==ExprKind::Star &&
              (!dmlGrammar().mysql || dialectParserTraits(context_.dialect).hasTiDbParserRules || !op || op->name!="COUNT"))
            fail("ALL wildcard is unavailable for this function/dialect");
        // ALL is the default for these calls. Normalize it away rather than
        // turning it into DISTINCT or a spurious identifier operand.
      }
      if (dmlGrammar().mysql && name.size()==1 && !name.front().quoted) {
        const auto function=asciiUpper(name.front().text);
        if (function=="INSERT" && args.size()!=4)
          fail("INSERT string function requires four expressions",DiagnosticCode::ExpectedToken);
        const bool bit=function=="BIT_AND" || function=="BIT_OR" || function=="BIT_XOR";
        const bool statistics=function=="STD" || function=="STDDEV" || function=="STDDEV_POP" ||
          function=="STDDEV_SAMP" || function=="VARIANCE" || function=="VAR_POP" || function=="VAR_SAMP";
        const bool jsonArray=function=="JSON_ARRAYAGG",jsonObject=function=="JSON_OBJECTAGG";
        if (distinct && !builtinAcceptsDistinct(context_.dialect,function))
          fail("DISTINCT is unavailable for this function in the selected dialect");
        if (((bit || statistics || (jsonArray && dialectParserTraits(context_.dialect).requiresStrictMysqlLikeOrRegExp)) && args.size()!=1) ||
            (jsonObject && args.size()!=2))
          fail("aggregate argument list does not match its native grammar");
        if (bit || statistics || jsonArray || jsonObject)
          for (const auto arg:args) {
            const auto kind = astExpr(arg).kind;
            if (kind == ExprKind::Star)
              fail("this aggregate requires an expression rather than a wildcard");
            if (kind == ExprKind::Row && mySqlJsonAggregate(context_.model.sourceProfile(), function))
              fail("JSON aggregates require scalar arguments");
          }
        const bool precision=(function=="NOW" && dialectParserTraits(context_.dialect).allowsMySqlDistinctCountCheck) || function=="CURTIME" || function=="UTC_TIME" ||
          function=="UTC_TIMESTAMP" || function=="CURRENT_TIME" || function=="CURRENT_TIMESTAMP" ||
          function=="LOCALTIME" || function=="LOCALTIMESTAMP";
        if ((function=="CURDATE" || function=="UTC_DATE" || function=="CURRENT_DATE") &&
            (distinct || !args.empty()))
          fail("date keyword function requires an empty argument list",DiagnosticCode::ExpectedToken);
        if (precision) {
          if (distinct || args.size()>1)
            fail("temporal function permits at most one integer precision",DiagnosticCode::ExpectedToken);
          if (!args.empty()) {
            const auto &argument=astExpr(args.front());
            if (argument.kind!=ExprKind::Number || argument.value.empty() ||
                argument.value.find_first_not_of("0123456789")!=std::string::npos)
              fail("temporal precision requires an unsigned integer literal",DiagnosticCode::ExpectedToken);
          }
        }
      }
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Db2) && !nativeName.empty() && (distinct || all) &&
          (at("OVER") || innerNullTreatment || windowNullTreatmentAhead() ||
           (nativeName == "NTH_VALUE" && at("FROM") && (at("FIRST", 1) || at("LAST", 1))))) {
        const auto op = builtinOperator(context_.dialect, {nativeName}, {false}, args.size());
        if (op && op->kind == RoutineKind::Window)
          fail("Db2 OLAP functions do not accept ALL or DISTINCT", DiagnosticCode::InvalidQueryShape);
      }
      args.insert(args.end(), orderKeys.begin(), orderKeys.end());
      if (cstRecorder_ && previous().range.end > token.range.begin) {
        if (previous().range.end > argsBegin) {
          cstRecorder_->recordSpan(cst::SyntaxKind::ArgumentList,
                                   {argsBegin, previous().range.end});
        }
        cstRecorder_->recordSpan(cst::SyntaxKind::FunctionCall,
                                 {token.range.begin, previous().range.end});
      }
      auto call = makeExpr(ExprKind::Call,
                {token.range.begin, previous().range.end},
                "",
                std::move(name),
                std::move(args));
      call.distinct = distinct;
      if (aggregateOrder) call.extraMut().aggregateInputOrder = std::move(aggregateOrder);
      if (innerNullTreatment) call.extraMut().windowNullTreatment = innerNullTreatment;
      return node(std::move(call));
    }
    const auto kind = !name.back().quoted && name.back().text == "*"
                          ? ExprKind::Star
                          : ExprKind::Name;
    const auto symbol = kind == ExprKind::Name && !lambdaScopes_.empty() ? lambdaReference(name) : 0;
    const auto iterSymbol = kind == ExprKind::Name && !oracleIteratorScopes_.empty() ? oracleIteratorReference(name) : 0;
    auto reference = makeExpr(kind, {token.range.begin, previous().range.end}, "", std::move(name), {});
    if (symbol || !lambdaScopes_.empty()) { auto &d = reference.duckDbMut(); d.lambdaSymbol = symbol; d.lambdaBodyName = !lambdaScopes_.empty(); }
    if (iterSymbol) reference.oracleMut().iteratorSymbol = iterSymbol;
    return node(std::move(reference));
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && at("`") && at("`", 2) &&
      tokens_[cursor_ + 1].kind == TokenKind::Word &&
      current().range.end == tokens_[cursor_ + 1].range.begin &&
      tokens_[cursor_ + 1].range.end == tokens_[cursor_ + 2].range.begin &&
      (cursor_ + 3 == tokens_.size() - 1 || at("FROM", 3) || at("WHERE", 3) ||
       at("AS", 3) || at(",", 3) || at(")", 3) || at(";", 3)))
    fail("PostgreSQL quoted identifiers require double quotes");
  if (current().kind == TokenKind::End || at(";") || at(")") || at(",") ||
      at("FROM") || at("WHERE") || at("THEN") || at("ELSE") || at("END") ||
      at("AND") || at("OR") || at("GROUP") || at("HAVING") || at("ORDER") || at("ESCAPE") ||
      (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) && at("GLOB")) ||
      (dmlGrammar().mysql && (at("XOR") || at("REGEXP") || at("RLIKE"))))
    fail("expected expression", DiagnosticCode::ExpectedToken, "expression");
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && current().kind==TokenKind::Word &&
      detail::isPostgresReservedOrTypeFunctionKeyword(asciiUpper(current().value)))
    fail("this PostgreSQL keyword cannot be used as an unquoted scalar column name");
  fail("expected expression; unsupported or incomplete syntax",
       DiagnosticCode::UnsupportedSyntax);
}
ExprId Parser::mySqlCharsetConversion(ExprId base, std::size_t begin, BasicTypeSpec<std::vector<std::string>> type) {
  if (completionNameAhead())
    for (auto charset : mySqlLiteralCharsets) nameCompletionProbe_->keywords.emplace_back(charset);
  const auto charset = mySqlLiteralCharacterSet("_" + current().value);
  if (charset.empty() || (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier &&
                          current().kind != TokenKind::String))
    fail("expected a MySQL character set", DiagnosticCode::ExpectedToken, "character set");
  const auto target = take(); if (dialectParserTraits(context_.dialect).hasMariaDbParserRules) eat("BINARY");
  if (!type.name.empty()) mysqlArraySuffix(begin, type, charset);
  expect(")");
  // USING converts encoding without a declared length. Keep that distinction
  // from CAST(... AS CHAR(n) CHARACTER SET ...) in the IR and the printer.
  const bool usingCharset = type.name.empty();
  if (usingCharset) {
    type.origin = target.range;
    pushTypeName(type, context_.dialect, charset == "binary" ? "BINARY" : "CHAR", false);
  }
  auto result = makeExpr(ExprKind::Convert, {begin, previous().range.end},
              usingCharset ? "CONVERT USING" : "CAST CHARACTER SET",
              {{target.value, target.kind != TokenKind::Word, target.range}}, {base}); if (cstRecorder_) { if (!usingCharset && type.origin.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin); if (previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConvertExpr, {begin, previous().range.end}); }
  result.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
  return node(std::move(result));
}
ExprId Parser::castType(ExprId base, std::size_t begin, bool closeParenthesis) {
  BasicTypeSpec<std::vector<std::string>> type;
  bool explicitInteger = false;
  if (mysqlIndexCast_ && mysqlIndexCast_->begin == begin && completionNameAhead()) {
    nameCompletionProbe_->keywords = {"UNSIGNED", "SIGNED", "CHAR", "DECIMAL", "DATE", "DATETIME", "TIME"};
    nameCompletionProbe_->keywordPunctuation = true;
  }
  if(dmlGrammar().mysql && (at("SIGNED") || at("UNSIGNED"))) {
    const auto token=take();type.origin=token.range;
    pushTypeName(type, context_.dialect, asciiUpper(token.value), false);
    explicitInteger = eat("INTEGER") || eat("INT");
    if (explicitInteger) type.origin.end = previous().range.end;
    else if (mysqlIndexCast_ && mysqlIndexCast_->begin == begin && completionNameAhead() && !at("INTEGER", 1))
      nameCompletionProbe_->keywords = {"INTEGER"};
  } else type=typeSpec();
  if (closeParenthesis && dmlGrammar().mysql && type.name.size() == 1 && !type.isQuoted(0) &&
      asciiUpper(type.name.front()) == "CHAR") {
    while (eat("BINARY") || eat("UNICODE") || eat("ASCII")) {}
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"CHARACTER SET", "CHARSET"};
    if (eat("CHARACTER")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"SET"};
      expect("SET");
      return mySqlCharsetConversion(base, begin, std::move(type));
    }
    if (eat("CHARSET")) return mySqlCharsetConversion(base, begin, std::move(type));
  }
  if (closeParenthesis) mysqlArraySuffix(begin, type, {}, explicitInteger);
  // Keep the compatibility name field, but the structured syntax owns modifiers,
  // lengths, signed scales and arrays. No SQL fragment is hidden in a string.
  auto name = typeNameAsQualified(type);
  if (closeParenthesis) { if (lexerDialectTraits(context_.dialect).isSparkSql || context_.options.extension == SqlExtension::BigQuery || dialectParserTraits(context_.dialect).hasH2ParserRules) { if (eat("COLLATE")) (void)namePart(); if (eat("FORMAT")) { if (eat("(")) { if (current().kind == TokenKind::String) take(); else (void)expression(); expect(")"); } else if (current().kind == TokenKind::String) take(); else if (dialectParserTraits(context_.dialect).hasH2ParserRules) (void)expression(); if (context_.options.extension == SqlExtension::BigQuery && eat("AT")) { expect("TIME"); expect("ZONE"); (void)expression(); } } } if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) || context_.options.extension == SqlExtension::OpenGauss) { if (eat("DEFAULT")) { if (!(at("ON") && at("CONVERSION", 1))) (void)expression(); expect("ON"); expect("CONVERSION"); expect("ERROR"); } if (context_.options.extension == SqlExtension::OpenGauss && current().kind == TokenKind::String) take(); while (eat(",")) (void)expression(); } expect(")"); }
  auto result = makeExpr(ExprKind::Cast,{begin,previous().range.end},{},std::move(name),{base}); if (cstRecorder_) { if (type.origin.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin); if (previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::CastExpression, {begin, previous().range.end}); }
  result.castType=std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
  return node(std::move(result));
}
ExprId Parser::postfix(ExprId base) { return base; }
ExprId Parser::sqlServerConversion(std::string function, std::size_t begin) {
  BasicTypeSpec<std::vector<std::string>> type;
  std::vector<ExprId> operands;
  if (function=="TRY_CAST") {
    operands.push_back(expression());
    expect("AS");
    type=typeSpec();
  } else {
    type=typeSpec();
    expect(",");
    operands.push_back(expression());
    if (eat(",")) operands.push_back(expression());
  }
  expect(")");
  for (const auto id:operands)
    if (astExpr(id).kind==ExprKind::Star)
      fail("type conversions require scalar value and style expressions");
  auto name = typeNameAsQualified(type);
  auto result = makeExpr(ExprKind::Convert,{begin,previous().range.end},std::move(function),std::move(name),std::move(operands)); if (cstRecorder_) { if (type.origin.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin); if (previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConvertExpr, {begin, previous().range.end}); }
  result.castType=std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
  return node(std::move(result));
}
ExprId Parser::sqlServerFullTextPredicate(QualifiedName name, std::size_t begin) {
  using Target = SqlServerFullTextTarget;
  using Site = SqlServerFullTextCompletion;
  SqlServerFullTextPredicate syntax;
  QualifiedName firstColumn;
  const auto complete = [&](Site site) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->sqlServerFullText = site;
    for (const auto &part : firstColumn)
      nameCompletionProbe_->sqlServerFullTextFirstColumn.push_back(
          canonicalIdentifier(context_.dialect, part.text, part.quoted));
  };
  const auto column = [&](Site site, bool allowWildcard) {
    complete(site);
    const auto start = current().range.begin;
    if (allowWildcard && eat("*"))
      return node(ExprKind::Star, previous().range, "", {}, {});
    QualifiedName parts{namePart()};
    if (site != Site::PropertyColumn)
      while (eat(".")) {
        if (parts.size() == 5)
          fail("SQL Server full-text column references support at most five name components");
        if (allowWildcard && eat("*")) {
          parts.push_back({"*", false, previous().range});
          return node(ExprKind::Star, {start, previous().range.end}, "", std::move(parts), {});
        }
        parts.push_back(namePart(true));
      }
    if (firstColumn.empty()) firstColumn = parts;
    return node(ExprKind::Name, {start, previous().range.end}, "", std::move(parts), {});
  };
  ExprId target;
  if (at("PROPERTY") && at("(", 1)) {
    take();
    expect("(");
    syntax.target = Target::Property;
    target = column(Site::PropertyColumn, false);
    expect(",");
    if (current().kind != TokenKind::String)
      fail("SQL Server full-text property requires a string literal");
    auto property = take();
    const auto raw = context_.source.slice(property.range);
    syntax.property = SqlServerFullTextProperty{std::move(property.value), property.range,
        !raw.empty() && (raw.front() == 'N' || raw.front() == 'n')};
    expect(")");
  } else if (eat("(")) {
    syntax.target = Target::Columns;
    const auto start = previous().range.begin;
    std::vector<ExprId> columns;
    do {
      if (columns.size() >= context_.options.limits.columnsPerQuery)
        fail("SQL Server full-text column limit exceeded", DiagnosticCode::ResourceLimit);
      columns.push_back(column(Site::Column, false));
    } while (eat(","));
    expect(")");
    target = node(ExprKind::Row, {start, previous().range.end}, "", {}, std::move(columns));
  } else {
    target = column(Site::Target, true);
    if (astExpr(target).kind == ExprKind::Star)
      syntax.target = Target::AllColumns;
  }
  expect(",");
  complete(Site::Search);
  std::vector<ExprId> arguments{target, sqlServerFullTextSearchTerm()};
  if (eat(",")) {
    complete(Site::LanguageKeyword);
    expect("LANGUAGE");
    complete(Site::LanguageValue);
    arguments.push_back(sqlServerFullTextLanguageTerm());
  }
  expect(")");
  auto call = makeExpr(ExprKind::Call, {begin, previous().range.end}, "", std::move(name), std::move(arguments));
  call.sqlServerMut().fullText = std::make_shared<const SqlServerFullTextPredicate>(std::move(syntax));
  return node(std::move(call));
}
} // namespace quesail::sql::compiler
