#include "quesail/sql/lexical_rules.hpp"
#include "quesail/sql/alternative_quote.hpp"
#include "quesail/sql/clickhouse_lexical.hpp"
#include "quesail/sql/client_line.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/warehouse_quoted_token.hpp"
#include <cctype>
#include <cstring>

namespace quesail::sql::lexical {
namespace {

bool wordStart(unsigned char c) { return isWordStartFast(c); }
bool wordPart(unsigned char c) { return isWordPartFast(c); }

bool iequalsAsciiWord(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (toAsciiUpperFast(static_cast<unsigned char>(a[i])) !=
        static_cast<unsigned char>(upperB[i])) {
      return false;
    }
  }
  return true;
}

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
  f.tracksH2ModeDirective = h2;
  f.usesGoogleQuotedToken = google;
  f.usesImpalaQuotedToken = d == compiler::Dialect::Impala;
  f.usesWarehouseQuotedToken = google || spark || d == compiler::Dialect::Impala;
  f.sqlServerAtWord = d == compiler::Dialect::SQLServer;
  f.sqlServerHashWord = d == compiler::Dialect::SQLServer;
  f.oracleHashInWord = d == compiler::Dialect::Oracle;
  f.intersystemsPercentWord = compiler::isInterSystemsSql(d);
  f.nationalStringPrefix =
      d == compiler::Dialect::SQLServer || d == compiler::Dialect::Oracle;
  f.isMySqlFamilyLexical = compiler::isMySqlDialect(d);
  f.isMySqlExactLexical =
      d == compiler::Dialect::MySQL && ext == compiler::SqlExtension::None;
  f.isPostgresFamilyLexical = pgFamily;
  f.isOracleFamilyLexical = d == compiler::Dialect::Oracle;
  f.isOracleOrMariaDbPackage =
      d == compiler::Dialect::Oracle || d == compiler::Dialect::MariaDB;
  f.isFirebirdLexical = d == compiler::Dialect::Firebird;
  f.isMonetDbLexical = monetDb;
  return f;
}

compiler::DialectProfile oracleReferenceProfile() noexcept {
  return compiler::DialectProfile{compiler::Dialect::Oracle, compiler::SqlExtension::None};
}

namespace {
bool isFirebirdModulePrefixLocal(const std::vector<std::string> &words) {
  const auto word = [&](std::size_t i) -> std::string_view {
    return i < words.size() ? std::string_view(words[i]) : std::string_view{};
  };
  const auto verb = word(0);
  if (verb == "EXECUTE") return word(1) == "BLOCK";
  if (verb != "CREATE" && verb != "ALTER" && verb != "RECREATE") return false;
  std::size_t object = 1;
  if (verb == "CREATE" && word(object) == "OR") {
    if (word(++object) != "ALTER") return false;
    ++object;
  }
  const auto kind = word(object);
  return kind == "FUNCTION" || kind == "PROCEDURE" || kind == "TRIGGER" ||
         kind == "PACKAGE";
}
} // namespace

bool isCompoundScriptPrefix(const std::vector<std::string> &words,
                            compiler::DialectProfile profile) {
  if (words.empty()) return false;
  const auto &operation = words.front();
  const auto d = profile.dialect;
  const bool pgFamily = d == compiler::Dialect::PostgreSQL;
  const bool isNativeMySql =
      (d == compiler::Dialect::MySQL || d == compiler::Dialect::MariaDB) &&
      profile.extension != compiler::SqlExtension::ClickHouse;
  if (d == compiler::Dialect::SapHana) {
    if (operation == "DO") return true;
    if (operation != "CREATE" && operation != "ALTER") return false;
    const std::size_t object =
        words.size() > 2 && words[1] == "OR" && words[2] == "REPLACE" ? 3u : 1u;
    return object < words.size() &&
           (words[object] == "PROCEDURE" || words[object] == "FUNCTION" ||
            words[object] == "TRIGGER");
  }
  if (pgFamily && operation == "DO") return true;
  if (d == compiler::Dialect::SparkSql && operation == "BEGIN" &&
      (words.size() < 2 || (words[1] != "TRANSACTION" && words[1] != "WORK")))
    return true;
  if ((pgFamily || d == compiler::Dialect::HsqlDb) && operation == "ALTER" &&
      words.size() > 2 && words[1] == "SPECIFIC" && words[2] == "ROUTINE")
    return true;
  if (d == compiler::Dialect::Firebird) return isFirebirdModulePrefixLocal(words);
  if (d == compiler::Dialect::Oracle) {
    if (operation == "BEGIN" || operation == "DECLARE") return true;
    if (words.size() > 5 && words[0] == "<" && words[1] == "<" &&
        words[3] == ">" && words[4] == ">" &&
        (words[5] == "BEGIN" || words[5] == "DECLARE"))
      return true;
  }
  const bool alterMySqlEvent = isNativeMySql && operation == "ALTER";
  if (operation != "CREATE" &&
      !(d == compiler::Dialect::SQLServer && operation == "ALTER") &&
      !(d == compiler::Dialect::Teradata && operation == "REPLACE") &&
      !alterMySqlEvent)
    return false;
  for (std::size_t i = 1; i < words.size(); ++i) {
    const auto &kind = words[i];
    if (isNativeMySql && kind == "EVENT") return true;
    if (kind == "PROCEDURE" || (d == compiler::Dialect::SQLServer && kind == "PROC") ||
        kind == "FUNCTION" || kind == "TRIGGER" ||
        (d == compiler::Dialect::Teradata && kind == "MACRO") ||
        ((d == compiler::Dialect::Oracle || isNativeMySql || pgFamily) && kind == "PACKAGE") ||
        (d == compiler::Dialect::Oracle && kind == "TYPE"))
      return !alterMySqlEvent;
    if (kind == "TABLE" || kind == "VIEW" || kind == "INDEX" ||
        kind == "DATABASE" || kind == "SCHEMA")
      return false;
  }
  return false;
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

bool supportsFastSimpleScriptSplit(compiler::DialectProfile profile) noexcept {
  using D = compiler::Dialect;
  using E = compiler::SqlExtension;
  if (profile.extension == E::ClickHouse || profile.extension == E::H2MsSqlServer) return false;
  switch (profile.dialect) {
  case D::Oracle:
  case D::SQLServer:
  case D::Firebird:
  case D::Teradata:
  case D::Exasol:
  case D::SparkSql:
  case D::Cassandra:
  case D::H2:
    return false;
  default:
    return true;
  }
}

namespace {

// Portable C++17 8-byte SWAR check: true iff all 8 bytes are plain ASCII
// bytes strictly inside [0x21..0x7E] or space (0x20) excluding delimiter/quote
// triggers. Uses memcpy so there is zero strict-aliasing UB.
inline bool isPlainWordOrSpaceByte(unsigned char b) noexcept {
  return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') ||
         (b >= '0' && b <= '9') || b == '_' || b == ' ' || b == '\t' || b == ',';
}

inline std::size_t skipPlainSingleQuotedSwar(std::string_view sql, std::size_t pos) noexcept {
  while (pos + 8 <= sql.size()) {
    std::uint64_t word = 0;
    std::memcpy(&word, sql.data() + pos, 8);
    // Reject words containing '\'' (0x27) or '\\' (0x5C) using classic zero-byte trick.
    const std::uint64_t xq = word ^ 0x2727272727272727ULL;
    const std::uint64_t xb = word ^ 0x5C5C5C5C5C5C5C5CULL;
    const std::uint64_t hasQ = (xq - 0x0101010101010101ULL) & ~xq & 0x8080808080808080ULL;
    const std::uint64_t hasB = (xb - 0x0101010101010101ULL) & ~xb & 0x8080808080808080ULL;
    if (hasQ || hasB) break;
    pos += 8;
  }
  return pos;
}

inline std::size_t skipPlainAsciiSpacesSwar(std::string_view sql, std::size_t pos) noexcept {
  while (pos + 8 <= sql.size()) {
    std::uint64_t word = 0;
    std::memcpy(&word, sql.data() + pos, 8);
    if (word != 0x2020202020202020ULL) break;
    pos += 8;
  }
  return pos;
}

} // namespace

bool scanSimpleStatementBoundaries(std::string_view sql,
                                   const DialectLexicalFlags &flags,
                                   std::vector<FastStatementSpan> &out) {
  out.clear();
  std::size_t pos = 0;
  if (sql.substr(0, 3) == "\xEF\xBB\xBF") pos = 3;

  std::size_t rawBegin = pos;
  std::size_t firstCode = std::string_view::npos;
  std::size_t lastCodeEnd = 0;
  int parenDepth = 0;
  bool atLineStart = true;
  bool prevWasCreate = false;
  bool prevWasSet = false;

  const auto flushStmt = [&](std::size_t rawEnd, bool terminated) {
    if (firstCode != std::string_view::npos) {
      FastStatementSpan span;
      span.begin = firstCode;
      span.end = lastCodeEnd;
      span.rawBegin = rawBegin;
      span.rawEnd = rawEnd;
      span.terminated = terminated;
      out.push_back(span);
    }
    rawBegin = rawEnd;
    firstCode = std::string_view::npos;
    lastCodeEnd = 0;
    prevWasCreate = false;
    prevWasSet = false;
  };

  while (pos < sql.size()) {
    pos = skipPlainAsciiSpacesSwar(sql, pos);
    if (pos >= sql.size()) break;
    const unsigned char ch = static_cast<unsigned char>(sql[pos]);
    if (isAsciiSpaceFast(ch)) {
      if (ch == '\n' || ch == '\r') atLineStart = true;
      ++pos;
      continue;
    }

    // Single-line comment
    if (const std::size_t lineEnd = scanLineComment(sql, pos, flags); lineEnd > pos) {
      pos = lineEnd;
      continue;
    }

    // Block comment (defer MySQL /*! executable comments to full splitter)
    if (ch == '/' && pos + 1 < sql.size() && sql[pos + 1] == '*') {
      if (pos + 2 < sql.size() && sql[pos + 2] == '!') return false;
      const ScanResult bc = scanBlockComment(sql, pos, flags.nestedComments);
      if (!bc.closed) return false;
      pos = bc.end;
      atLineStart = false;
      continue;
    }

    // Oracle/Firebird q'[...]' alternative quote
    if (flags.alternativeQuote) {
      if (const std::size_t delim = detail::alternativeQuoteOffset(sql.substr(pos), flags.alternativeQuoteOracle)) {
        const auto quote = detail::alternativeQuote(sql.substr(pos), delim);
        const auto close = sql.find(quote.terminator, pos + quote.payloadOffset);
        if (close == std::string_view::npos) return false;
        if (firstCode == std::string_view::npos) firstCode = pos;
        pos = close + quote.terminator.size();
        lastCodeEnd = pos;
        atLineStart = false;
        prevWasCreate = false;
        prevWasSet = false;
        continue;
      }
    }

    // Dollar quote
    if (flags.dollarQuoting && ch == '$') {
      const ScanResult dq = scanDollarQuote(sql, pos, flags.doubleDollarOnly);
      if (dq.matched) {
        if (!dq.closed) return false;
        if (firstCode == std::string_view::npos) firstCode = pos;
        pos = dq.end;
        lastCodeEnd = pos;
        atLineStart = false;
        prevWasCreate = false;
        prevWasSet = false;
        continue;
      }
    }

    // SWAR fast-path for long plain single-quoted string literals.
    if (ch == '\'' && pos + 16 <= sql.size()) {
      const std::size_t afterRun = skipPlainSingleQuotedSwar(sql, pos + 1);
      if (afterRun < sql.size() && sql[afterRun] == '\'' &&
          (afterRun + 1 >= sql.size() || sql[afterRun + 1] != '\'')) {
        if (firstCode == std::string_view::npos) firstCode = pos;
        pos = afterRun + 1;
        lastCodeEnd = pos;
        atLineStart = false;
        prevWasCreate = false;
        prevWasSet = false;
        continue;
      }
    }

    // Quoted strings and identifiers
    const ScanResult qt = scanQuotedToken(sql, pos, flags);
    if (qt.matched) {
      if (!qt.closed) return false;
      if (firstCode == std::string_view::npos) firstCode = pos;
      pos = qt.end;
      lastCodeEnd = pos;
      atLineStart = false;
      prevWasCreate = false;
      prevWasSet = false;
      continue;
    }

    // Words: bail out cleanly on procedural or client-command keywords.
    if (isWordStartFast(ch)) {
      const std::size_t start = pos++;
      while (pos < sql.size() && isWordPartFast(static_cast<unsigned char>(sql[pos]))) ++pos;
      const std::string_view word = sql.substr(start, pos - start);
      if (iequalsAsciiWord(word, "BEGIN") ||
          iequalsAsciiWord(word, "CASE") ||
          iequalsAsciiWord(word, "DECLARE") ||
          iequalsAsciiWord(word, "DELIMITER") ||
          iequalsAsciiWord(word, "DO") ||
          (atLineStart && iequalsAsciiWord(word, "GO")) ||
          (prevWasSet && (iequalsAsciiWord(word, "TERM") || iequalsAsciiWord(word, "MODE"))) ||
          (prevWasCreate && (iequalsAsciiWord(word, "PROCEDURE") ||
                             iequalsAsciiWord(word, "FUNCTION") ||
                             iequalsAsciiWord(word, "TRIGGER") ||
                             iequalsAsciiWord(word, "PACKAGE") ||
                             iequalsAsciiWord(word, "EVENT") ||
                             iequalsAsciiWord(word, "LIBRARY")))) {
        return false;
      }
      prevWasCreate = iequalsAsciiWord(word, "CREATE") ||
                      (prevWasCreate && (iequalsAsciiWord(word, "OR") ||
                                         iequalsAsciiWord(word, "REPLACE") ||
                                         iequalsAsciiWord(word, "TEMP") ||
                                         iequalsAsciiWord(word, "TEMPORARY") ||
                                         iequalsAsciiWord(word, "DEFINER")));
      prevWasSet = iequalsAsciiWord(word, "SET");
      if (firstCode == std::string_view::npos) firstCode = start;
      lastCodeEnd = pos;
      atLineStart = false;
      continue;
    }

    // Standalone '/' or '!' on its own line (Oracle/Firebird slash, MySQL/Spark !set plsqlUseSlash)
    // and MySQL '\G'/'\g' client delimiters must fall back to the full splitter.
    if ((ch == '/' || ch == '!') && atLineStart) return false;
    if (ch == '\\' && pos + 1 < sql.size() && (sql[pos + 1] == 'G' || sql[pos + 1] == 'g')) return false;

    if (ch == '(') {
      ++parenDepth;
    } else if (ch == ')') {
      if (parenDepth == 0) return false;
      --parenDepth;
    } else if (ch == ';' && parenDepth == 0) {
      flushStmt(pos + 1, true);
      ++pos;
      atLineStart = false;
      continue;
    }

    if (firstCode == std::string_view::npos) firstCode = pos;
    ++pos;
    lastCodeEnd = pos;
    atLineStart = false;
    prevWasCreate = false;
    prevWasSet = false;
  }

  if (parenDepth != 0) return false;
  flushStmt(sql.size(), false);
  (void)isPlainWordOrSpaceByte;
  return true;
}

} // namespace quesail::sql::lexical
