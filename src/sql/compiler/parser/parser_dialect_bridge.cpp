#include "parser.hpp"
#include "clickhouse_arrays.hpp"
#include "doris_signature.hpp"
#include "mysql_variables.hpp"
#include "oracle_collection.hpp"
#include "postgresql_keywords.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/oracle_null_functions.hpp"
#include "sqlserver_session.hpp"
#include "sqlserver_syntax.hpp"
#include "trino_binary.hpp"

namespace quesail::sql::compiler::detail {

std::size_t dorisCollectionPathLimit() {
  return dorisCollectionLimit;
}

bool isClickHouseArrayFunction(std::string_view name) {
  return clickHouseArrayFunction(name) != nullptr;
}

bool isMySqlCanonicalUserVariable(std::string_view name) {
  return isCanonicalMySqlUserVariable(name);
}

bool hasOracleCollectionMethod(std::string_view name) {
  return oracleCollectionMethodSpec(name) != nullptr;
}

bool isOracleNullFunction(DialectProfile profile, std::string_view name) {
  return oracleNullFunctionName(profile, name);
}

bool isPostgresReservedOrTypeFunctionKeyword(std::string_view upper) {
  const auto kind = postgresKeywordClass(upper);
  return kind == PostgreSqlKeywordClass::Reserved || kind == PostgreSqlKeywordClass::TypeFunction;
}

bool isPostgresSimilarMatchOperator(std::string_view op) {
  return postgresSimilarMatchOperator(op);
}

bool isSqlServerQuoteChangingSet(const std::vector<Token> &tokens, std::size_t index, Compilation &context) {
  const auto word = [&](std::size_t offset, std::string_view name) {
    return offset < tokens.size() && tokens[offset].kind == TokenKind::Word &&
           asciiUpper(tokens[offset].value) == name;
  };
  if (!word(index, "SET")) return false;
  bool changesQuoting = false;
  for (++index; index + 1 < tokens.size() && tokens[index].kind == TokenKind::Word; index += 2) {
    if ((index & 255u) == 0) checkStop(context);
    const auto *setting = sqlServerSetSpelling(tokens[index].value, false);
    if (!setting) return false;
    changesQuoting |= setting->option == SqlServerSetOption::QuotedIdentifier ||
                      setting->option == SqlServerSetOption::AnsiDefaults;
    if (word(index + 1, "ON") || word(index + 1, "OFF")) return changesQuoting;
    if (tokens[index + 1].kind != TokenKind::Symbol || tokens[index + 1].value != ",") return false;
  }
  return false;
}

std::optional<bool> sqlServerQuotedIdentifierChange(const SqlServerSet &syntax) {
  return sqlServerSessionChange(syntax, SqlServerSetOption::QuotedIdentifier);
}

bool isSqlServerBatchExclusiveDdl(StatementKind kind, ObjectKind object) {
  return sqlServerDefinitionRequiresBatch(kind, object);
}

std::optional<std::string> parseTrinoBinaryLiteralDigits(std::string_view payload, bool unicodeWhitespace) {
  return trinoBinaryLiteralDigits(payload, unicodeWhitespace);
}

} // namespace quesail::sql::compiler::detail
