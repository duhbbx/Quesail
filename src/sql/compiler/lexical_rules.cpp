#include "quesail/sql/lexical_rules.hpp"
#include "quesail/sql/alternative_quote.hpp"
#include "quesail/sql/clickhouse_lexical.hpp"
#include "quesail/sql/client_line.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/warehouse_quoted_token.hpp"
#include <cctype>

namespace quesail::sql::lexical {
namespace {

bool wordStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 128; }
bool wordPart(unsigned char c) { return wordStart(c) || std::isdigit(c) || c == '$'; }

} // namespace

DialectLexicalFlags flagsForProfile(compiler::DialectProfile profile) {
  DialectLexicalFlags f;
  const auto d = profile.dialect;
  const auto ext = profile.extension;

  const bool pgFamily = d == compiler::Dialect::PostgreSQL;
  const bool mysqlFamily = compiler::isMySqlDialect(d) && ext != compiler::SqlExtension::ClickHouse;
  const bool h2 = d == compiler::Dialect::H2;
  const bool google = d == compiler::Dialect::GoogleSql;
  const bool snowflake = d == compiler::Dialect::Snowflake;
  const bool databend = d == compiler::Dialect::Databend;
  const bool spark = d == compiler::Dialect::SparkSql;
  const bool tdengine = d == compiler::Dialect::Tdengine;
  const bool monetDb = d == compiler::Dialect::MonetDb;

  f.nestedComments = pgFamily || d == compiler::Dialect::SQLServer || spark || h2 ||
                     d == compiler::Dialect::SqlAnywhere || monetDb;
  f.hashLineComment = mysqlFamily || google || monetDb;
  f.slashSlashComment = h2 || d == compiler::Dialect::Drill || d == compiler::Dialect::SqlAnywhere;
  f.mySqlDashComment = d == compiler::Dialect::MySQL && ext == compiler::SqlExtension::None;
  f.crEndsLineComment = google || h2 || d == compiler::Dialect::SQLServer || pgFamily;

  f.dollarQuoting = pgFamily || d == compiler::Dialect::Trino || snowflake || databend || h2 ||
                    spark || d == compiler::Dialect::Vertica || d == compiler::Dialect::Cassandra;
  f.doubleDollarOnly = !pgFamily && d != compiler::Dialect::Trino;

  f.unicodeEscapeIdent = pgFamily || h2 || monetDb;
  f.pgBitHexLiteral = pgFamily;
  f.backtickIdent = d == compiler::Dialect::SQLite || d == compiler::Dialect::MySQL ||
                    d == compiler::Dialect::MariaDB || d == compiler::Dialect::OceanBase ||
                    d == compiler::Dialect::TiDB || databend || h2 || tdengine ||
                    d == compiler::Dialect::IoTDbTree;
  f.bracketIdent = d == compiler::Dialect::SQLite || d == compiler::Dialect::SQLServer ||
                   d == compiler::Dialect::Access || ext == compiler::SqlExtension::H2MsSqlServer;
  f.accessDateLiteral = d == compiler::Dialect::Access;
  f.doubleQuoteString = d == compiler::Dialect::MySQL || d == compiler::Dialect::MariaDB ||
                        d == compiler::Dialect::OceanBase || d == compiler::Dialect::TiDB ||
                        d == compiler::Dialect::Access || tdengine;

  f.pgEscapeString = pgFamily;
  f.cockroachByteEscape = ext == compiler::SqlExtension::CockroachDb;
  f.backslashEscapesInSingle = mysqlFamily || tdengine || snowflake || databend;
  f.backslashEscapesInDouble = mysqlFamily || tdengine;
  f.doubleBracketEscape = d == compiler::Dialect::SQLServer || d == compiler::Dialect::Access;

  f.alternativeQuote = d == compiler::Dialect::Oracle || d == compiler::Dialect::Firebird;
  f.alternativeQuoteOracle = d == compiler::Dialect::Oracle;
  return f;
}

std::size_t scanLineComment(std::string_view s, std::size_t pos, const DialectLexicalFlags &flags) {
  if (pos >= s.size()) return pos;
  const bool dashMatch = s[pos] == '-' && (flags.mySqlDashComment
      ? detail::mySqlDashComment(s, pos)
      : s.substr(pos, 2) == "--");
  const bool hashMatch = flags.hashLineComment && s[pos] == '#';
  const bool slashSlashMatch = flags.slashSlashComment && s.substr(pos, 2) == "//";
  if (!dashMatch && !hashMatch && !slashSlashMatch) return pos;
  auto i = pos;
  while (i < s.size() && s[i] != '\n' && (!flags.crEndsLineComment || s[i] != '\r')) ++i;
  return i;
}

ScanResult scanBlockComment(std::string_view s, std::size_t pos, bool nestedComments) {
  if (s.substr(pos, 2) != "/*") return {};
  auto i = pos + 2;
  int depth = 1;
  while (i < s.size() && depth > 0) {
    if (nestedComments && s.substr(i, 2) == "/*") {
      ++depth;
      i += 2;
    } else if (s.substr(i, 2) == "*/") {
      --depth;
      i += 2;
    } else {
      ++i;
    }
  }
  return {true, depth == 0, false, i};
}

ScanResult scanDollarQuote(std::string_view s, std::size_t pos, bool doubleDollarOnly) {
  if (pos >= s.size() || s[pos] != '$') return {};
  if (doubleDollarOnly && s.substr(pos, 2) != "$$") return {};
  auto end = pos + 1;
  while (end < s.size() &&
         (wordStart(static_cast<unsigned char>(s[end])) ||
          (end > pos + 1 && std::isdigit(static_cast<unsigned char>(s[end])))))
    ++end;
  if (end >= s.size() || s[end] != '$') return {};
  const auto tag = s.substr(pos, end - pos + 1);
  const auto close = s.find(tag, end + 1);
  if (close == std::string_view::npos) return {true, false, true, s.size()};
  return {true, true, true, close + tag.size()};
}

ScanResult scanQuotedToken(std::string_view s, std::size_t pos, const DialectLexicalFlags &flags,
                           bool bracketIdentOverride) {
  if (pos >= s.size()) return {};
  const bool allowBracket = flags.bracketIdent || bracketIdentOverride;
  const bool unicodeIdent = flags.unicodeEscapeIdent &&
      (s.substr(pos, 3) == "U&\"" || s.substr(pos, 3) == "u&\"");
  const bool bitHex = flags.pgBitHexLiteral && pos + 1 < s.size() && s[pos + 1] == '\'' &&
      (s[pos] == 'B' || s[pos] == 'b' || s[pos] == 'X' || s[pos] == 'x');
  const bool plainQuote = s[pos] == '\'' || s[pos] == '"' ||
      (flags.backtickIdent && s[pos] == '`') ||
      (allowBracket && s[pos] == '[') ||
      (flags.accessDateLiteral && s[pos] == '#');
  if (!unicodeIdent && !bitHex && !plainQuote) return {};

  auto i = pos;
  if (unicodeIdent) i += 2;
  else if (bitHex) ++i;

  const char opening = s[i++];
  const char closing = opening == '[' ? ']' : opening;
  bool closed = false;
  const bool pgEscape = flags.pgEscapeString && opening == '\'' && pos > 0 &&
      (s[pos - 1] == 'e' || s[pos - 1] == 'E') &&
      (pos == 1 || !wordPart(static_cast<unsigned char>(s[pos - 2])));
  const bool byteEscape = flags.cockroachByteEscape && s[pos] == 'b' && opening == '\'';
  const bool backslashEscapes = pgEscape || byteEscape ||
      (opening == '\'' && flags.backslashEscapesInSingle) ||
      (opening == '"' && flags.backslashEscapesInDouble);

  while (i < s.size()) {
    if (s[i] == '\\' && backslashEscapes && i + 1 < s.size()) {
      i += 2;
      continue;
    }
    if (s[i++] == closing) {
      if (opening != '#' && (opening != '[' || flags.doubleBracketEscape) &&
          i < s.size() && s[i] == closing) {
        ++i;
        continue;
      }
      closed = true;
      break;
    }
  }
  const bool isString = opening == '\'' || opening == '#' ||
      (opening == '"' && flags.doubleQuoteString);
  return {true, closed, isString, i};
}

std::size_t scanMultiCharOperator(std::string_view s, std::size_t pos, compiler::DialectProfile profile) {
  if (pos >= s.size()) return pos;
  if (profile.extension == compiler::SqlExtension::CockroachDb && s.substr(pos, 3) == ":::")
    return pos + 3;
  if (profile.dialect == compiler::Dialect::PostgreSQL && s[pos] == '<' &&
      compiler::postgresDistanceOperator(profile, s.substr(pos, 3)) != compiler::PostgresDistance::None)
    return pos + 3;
  if (pos + 1 < s.size()) {
    const auto pair = s.substr(pos, 2);
    if (pair == "<=" || pair == ">=" || pair == "<>" || pair == "!=" ||
        pair == "||" || pair == "::" || pair == "->") {
      if (pair == "->" && pos + 2 < s.size() && s[pos + 2] == '>') return pos + 3;
      return pos + 2;
    }
  }
  return pos + 1;
}

} // namespace quesail::sql::lexical
