// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "parser.hpp"
#include "../../postgres_parameter.hpp"
#include "polardb_postgres.hpp"
#include "quesail/sql/clickhouse_lexical.hpp"
#include "quesail/sql/alternative_quote.hpp"
#include "quesail/sql/lexical_rules.hpp"
#include "quesail/sql/simd_scanner.hpp"
#include "firebird_numeric.hpp"
#include "mysql_variables.hpp"
#include "quesail/sql/client_line.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/warehouse_quoted_token.hpp"
#include "sql_literal.hpp"
#include "spark_literals.hpp"
#include "sqlserver_local_scalar.hpp"
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace quesail::sql::compiler {
namespace lexer_scanners {

using EmitFn = std::function<void(TokenKind, std::size_t, std::string)>;

bool alpha(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
         c >= 128;
}

bool digit(unsigned char c) { return c >= '0' && c <= '9'; }

bool word(unsigned char c) { return alpha(c) || digit(c) || c == '$'; }

bool cqlHex(char ch) {
  return digit(static_cast<unsigned char>(ch)) || (ch >= 'a' && ch <= 'f') ||
         (ch >= 'A' && ch <= 'F');
}

bool space(unsigned char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

// IoTDB accepts bare ISO dates and timestamps in comparison and insert expressions.
std::size_t ioTDbDateTimeLength(std::string_view value) {
  const auto digits = [&](std::size_t offset, std::size_t length) {
    if (offset + length > value.size()) return false;
    for (const auto ch : value.substr(offset, length))
      if (!digit(static_cast<unsigned char>(ch))) return false;
    return true;
  };
  if (!digits(0, 4) || !digits(5, 2) || !digits(8, 2) || value[4] != '-' || value[7] != '-')
    return 0;
  std::size_t end = 10;
  if (value.size() > end && (value[end] == 'T' || value[end] == 't' || value[end] == ' ')) {
    const bool explicitSeparator = value[end] != ' ';
    auto time = end + 1;
    while (!explicitSeparator && time < value.size() && value[time] == ' ') ++time;
    if (digits(time, 2) && digits(time + 3, 2) && digits(time + 6, 2) &&
        value[time + 2] == ':' && value[time + 5] == ':') {
      end = time + 8;
      if (end + 1 < value.size() && value[end] == '.' && digit(static_cast<unsigned char>(value[end + 1]))) {
        ++end;
        while (end < value.size() && digit(static_cast<unsigned char>(value[end]))) ++end;
      }
      if (end < value.size() && (value[end] == 'Z' || value[end] == 'z')) ++end;
      else if (end < value.size() && (value[end] == '+' || value[end] == '-') &&
               digits(end + 1, 2) && digits(end + 4, 2) && value[end + 3] == ':')
        end += 6;
    } else if (explicitSeparator) return 0;
  }
  if (end < value.size() && (alpha(static_cast<unsigned char>(value[end])) ||
                             digit(static_cast<unsigned char>(value[end]))))
    return 0;
  return end;
}

bool cqlUuid(std::string_view text) {
  if (text.size() < 36 || (text.size() > 36 && word(static_cast<unsigned char>(text[36]))))
    return false;
  for (std::size_t i = 0; i < 36; ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (text[i] != '-') return false;
    } else if (!cqlHex(text[i])) return false;
  }
  return true;
}

std::size_t cqlDurationLength(std::string_view input) {
  // Matches CQL quantity-unit duration literals such as 1y2mo3d4h5m6s, 10ms, 500us, 500µs, 100ns, 2w.
  const auto asciiLower = [](char ch) -> char {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
  };
  const auto matchUnit = [&](std::size_t pos, std::size_t &unitLen) -> int {
    if (pos >= input.size()) return -1;
    // Check UTF-8 micro sign + 's': 0xC2 0xB5 's'
    if (pos + 3 <= input.size() &&
        static_cast<unsigned char>(input[pos]) == 0xc2 &&
        static_cast<unsigned char>(input[pos + 1]) == 0xb5 &&
        asciiLower(input[pos + 2]) == 's') {
      unitLen = 3;
      return 1; // us
    }
    const char c0 = asciiLower(input[pos]);
    const char c1 = (pos + 1 < input.size()) ? asciiLower(input[pos + 1]) : '\0';
    if (c0 == 'm' && c1 == 'o') { unitLen = 2; return 8; } // mo
    if (c0 == 'm' && c1 == 's') { unitLen = 2; return 2; } // ms
    if (c0 == 'u' && c1 == 's') { unitLen = 2; return 1; } // us
    if (c0 == 'n' && c1 == 's') { unitLen = 2; return 0; } // ns
    unitLen = 1;
    switch (c0) {
    case 'y': return 9;
    case 'w': return 7;
    case 'd': return 6;
    case 'h': return 5;
    case 'm': return 4;
    case 's': return 3;
    default: return -1;
    }
  };
  std::size_t pos = 0;
  int lastRank = 100;
  bool seenAny = false;
  while (pos < input.size() && digit(static_cast<unsigned char>(input[pos]))) {
    const std::size_t numStart = pos;
    while (pos < input.size() && digit(static_cast<unsigned char>(input[pos]))) ++pos;
    if (pos == numStart) break;
    std::size_t unitLen = 0;
    const int rank = matchUnit(pos, unitLen);
    if (rank < 0 || rank >= lastRank) return 0;
    pos += unitLen;
    lastRank = rank;
    seenAny = true;
  }
  if (!seenAny) return 0;
  // Trailing identifier/word characters invalidate the duration literal (e.g. 1yfoo, 123abc).
  if (pos < input.size() && word(static_cast<unsigned char>(input[pos]))) return 0;
  return pos;
}

std::size_t utf8CharacterBytes(std::string_view input, bool allowNul) {
  const auto first = static_cast<unsigned char>(input.front());
  if (first < 128) return first || allowNul ? 1 : 0;
  std::size_t count = 0;
  std::uint32_t codepoint = 0;
  if (first >= 0xc2 && first <= 0xdf) {
    count = 2;
    codepoint = first & 31;
  } else if (first >= 0xe0 && first <= 0xef) {
    count = 3;
    codepoint = first & 15;
  } else if (first >= 0xf0 && first <= 0xf4) {
    count = 4;
    codepoint = first & 7;
  }
  if (!count || input.size() < count) return 0;
  for (std::size_t i = 1; i < count; ++i) {
    const auto next = static_cast<unsigned char>(input[i]);
    if ((next & 0xc0) != 0x80) return 0;
    codepoint = (codepoint << 6) | (next & 63);
  }
  const auto minimum = count == 2 ? 0x80u : count == 3 ? 0x800u : 0x10000u;
  return codepoint >= minimum && codepoint <= 0x10ffff &&
         !(codepoint >= 0xd800 && codepoint <= 0xdfff) ? count : 0;
}

bool validUTF8(Compilation &c) {
  const std::string_view input = c.source.text();
  for (std::size_t i = 0; i < input.size();) {
    if ((i & 4095u) == 0) checkStop(c);
    const std::size_t chunkEnd = std::min((i & ~std::size_t(4095u)) + 4096u, input.size());
    const std::size_t asciiEnd = simd::validateAsciiPrefixSimd(input.substr(0, chunkEnd), i);
    if (asciiEnd > i) {
      i = asciiEnd;
      if (i >= chunkEnd) continue;
    }
    const auto count = utf8CharacterBytes(input.substr(i), false);
    if (!count) {
      c.report(DiagnosticCode::InvalidEncoding, {i, i + 1}, "expected UTF-8 without NUL bytes");
      return false;
    }
    i += count;
  }
  return true;
}

void scanCouchbaseQuoted(Compilation &c, const std::string &s, std::size_t &i,
                         std::size_t start, char delimiter,
                         std::optional<std::size_t> &unfinishedIdentifier,
                         const EmitFn &emit) {
  const bool identifier = delimiter == '`';
  ++i;
  std::string value;
  std::size_t nextCancellationCheck = i;
  while (i < s.size()) {
    if (i >= nextCancellationCheck) {
      checkStop(c);
      nextCancellationCheck = i + 4096;
    }
    const auto ch = s[i++];
    if (ch == delimiter) {
      if (delimiter != '"' && i < s.size() && s[i] == delimiter) {
        value += delimiter;
        ++i;
        continue;
      }
      emit(identifier ? TokenKind::Identifier : TokenKind::String, start, std::move(value));
      return;
    }
    if (ch == '\\' && !identifier) {
      const auto escape = i - 1;
      const auto decoded = decodeCouchbaseSqlEscape(std::string_view(s).substr(escape));
      if (!decoded) {
        c.report(DiagnosticCode::LexicalError, {escape, std::min(escape + 2, s.size())},
                 "invalid Couchbase SQL++ escape sequence");
        return;
      }
      value.append(decoded->bytes.data(), decoded->decodedWidth);
      i = escape + decoded->encodedWidth;
    } else if (static_cast<unsigned char>(ch) < 0x20 && !identifier) {
      c.report(DiagnosticCode::LexicalError, {start, i},
               "Couchbase SQL++ string control characters must be escaped");
      return;
    } else {
      value += ch;
    }
  }
  if (identifier) unfinishedIdentifier = start;
  c.report(DiagnosticCode::LexicalError, {start, i},
           "unterminated Couchbase SQL++ quoted token");
}

bool scanCouchbaseToken(Compilation &c, const std::string &s, std::size_t &i,
                        std::size_t start,
                        std::optional<std::size_t> &unfinishedIdentifier,
                        const EmitFn &emit) {
  const auto asciiNameStart = [](unsigned char ch) { return ch < 128 && alpha(ch); };
  const auto asciiNamePart = [&](unsigned char ch) { return asciiNameStart(ch) || digit(ch); };
  const auto ch = s[i];
  if (ch == '"' || ch == '\'' || ch == '`') {
    scanCouchbaseQuoted(c, s, i, start, ch, unfinishedIdentifier, emit);
    return true;
  }
  if (ch == '?' || ch == '$') {
    ++i;
    if (ch == '$') {
      if (i < s.size() && s[i] == '0') {
        ++i;
        c.report(DiagnosticCode::LexicalError, {start, i},
                 "Couchbase SQL++ parameter positions start at one");
        return true;
      }
      const bool positional = i < s.size() && digit(static_cast<unsigned char>(s[i]));
      while (i < s.size() && (positional ? digit(static_cast<unsigned char>(s[i]))
                                         : asciiNamePart(static_cast<unsigned char>(s[i])))) {
        if ((i & 4095u) == 0) checkStop(c);
        ++i;
      }
      if (i == start + 1) {
        c.report(DiagnosticCode::LexicalError, {start, i},
                 "expected Couchbase SQL++ parameter name or position");
        return true;
      }
    }
    emit(TokenKind::Parameter, start, s.substr(start, i - start));
    return true;
  }
  if (asciiNameStart(static_cast<unsigned char>(ch))) {
    do {
      if ((i & 4095u) == 0) checkStop(c);
      ++i;
    } while (i < s.size() && asciiNamePart(static_cast<unsigned char>(s[i])));
    emit(TokenKind::Word, start, s.substr(start, i - start));
    return true;
  }
  if (static_cast<unsigned char>(ch) >= 128) {
    i += utf8CharacterBytes(std::string_view(s).substr(i), false);
    c.report(DiagnosticCode::LexicalError, {start, i},
             "Couchbase SQL++ non-ASCII identifiers require backticks");
    return true;
  }
  if (!digit(static_cast<unsigned char>(ch))) return false;
  const auto digits = [&] {
    while (i < s.size() && digit(static_cast<unsigned char>(s[i]))) {
      if ((i & 4095u) == 0) checkStop(c);
      ++i;
    }
  };
  if (ch == '0') {
    ++i;
    if (i < s.size() && digit(static_cast<unsigned char>(s[i]))) {
      digits();
      c.report(DiagnosticCode::LexicalError, {start, i},
               "Couchbase SQL++ decimal numbers cannot start with a leading zero");
      return true;
    }
  } else {
    digits();
  }
  if (i + 1 < s.size() && s[i] == '.' && digit(static_cast<unsigned char>(s[i + 1]))) {
    ++i;
    digits();
  }
  if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
    ++i;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
    const auto exponent = i;
    digits();
    if (i == exponent) {
      c.report(DiagnosticCode::LexicalError, {start, i},
               "expected Couchbase SQL++ exponent digits");
      return true;
    }
  }
  if (i < s.size() && asciiNameStart(static_cast<unsigned char>(s[i]))) {
    while (i < s.size() && asciiNamePart(static_cast<unsigned char>(s[i]))) {
      if ((i & 4095u) == 0) checkStop(c);
      ++i;
    }
    c.report(DiagnosticCode::LexicalError, {start, i}, "invalid Couchbase SQL++ number");
    return true;
  }
  emit(TokenKind::Number, start, s.substr(start, i - start));
  return true;
}

void scanWarehouseQuoted(Compilation &c, const std::string &s, std::size_t &i,
                         std::size_t start,
                         const ::quesail::sql::detail::WarehouseQuotedToken &literal,
                         bool google,
                         std::optional<std::size_t> &unfinishedIdentifier,
                         const EmitFn &emit) {
  i = literal.end;
  if (!literal.closed) {
    if (literal.identifier) unfinishedIdentifier = start;
    c.report(DiagnosticCode::LexicalError, {start, i}, "unterminated quoted SQL token");
    return;
  }
  const auto body = std::string_view(s).substr(literal.payloadBegin, literal.payloadEnd - literal.payloadBegin);
  std::string value;
  if (google) {
    std::size_t nextCancellationCheck = 0;
    for (std::size_t pos = 0; pos < body.size();) {
      if (pos >= nextCancellationCheck) {
        checkStop(c);
        nextCancellationCheck = pos + 4096;
      }
      const auto ch = body[pos];
      if (ch == '\\' && !literal.raw) {
        const auto decoded = decodeGoogleSqlEscape(body.substr(pos), literal.bytes);
        if (!decoded) {
          const auto offset = literal.payloadBegin + pos;
          c.report(DiagnosticCode::LexicalError, {offset, std::min(offset + 2, literal.payloadEnd)},
                   "invalid GoogleSQL escape sequence");
          return;
        }
        value.append(decoded->bytes.data(), decoded->decodedWidth);
        pos += decoded->encodedWidth;
      } else {
        value += ch;
        ++pos;
      }
    }
    if (literal.identifier && value.empty())
      c.report(DiagnosticCode::LexicalError, {start, i}, "empty quoted identifier");
    else if (literal.bytes) emit(TokenKind::BinaryLiteral, start, encodeHexOctets(value));
    else emit(literal.identifier ? TokenKind::Identifier : TokenKind::String, start, std::move(value));
    return;
  }
  for (std::size_t pos = 0; pos < body.size();) {
    const auto ch = body[pos++];
    if (literal.identifier && ch == '`') {
      value += ch;
      ++pos;
    } else if (ch == '\\' && !literal.raw && !literal.identifier) {
      const auto escape = body[pos++];
      switch (escape) {
      case 'b': value += '\b'; break;
      case 'f': value += '\f'; break;
      case 'n': value += '\n'; break;
      case 'r': value += '\r'; break;
      case 't': value += '\t'; break;
      case 'a': value += 'a'; break;
      case 'v': value += 'v'; break;
      case '\\': case '\'': case '"': case '`': case '?': value += escape; break;
      default:
        if (c.options.extension == SqlExtension::Hive && escape >= '0' && escape <= '7') {
          unsigned oct = unsigned(escape - '0');
          for (int n = 0; n < 2 && pos < body.size() && body[pos] >= '0' && body[pos] <= '7'; ++n)
            oct = oct * 8 + unsigned(body[pos++] - '0');
          value += static_cast<char>(oct & 0xffu);
          break;
        }
        if (escape == 'u' || escape == 'U' || digit(static_cast<unsigned char>(escape))) {
          c.report(DiagnosticCode::UnsupportedSyntax, {literal.payloadBegin + pos - 2, literal.payloadBegin + pos},
                   "this SQL escape is not modeled by the local lexer");
          return;
        }
        if (escape == '%' || escape == '_') value += '\\';
        value += escape;
        break;
      }
    } else {
      value += ch;
    }
  }
  if (literal.identifier && value.empty())
    c.report(DiagnosticCode::LexicalError, {start, i}, "empty quoted identifier");
  else emit(literal.identifier ? TokenKind::Identifier : TokenKind::String, start, std::move(value));
}

void scanClickHouseIdentifierPrefix(const std::string &s, std::size_t &i) {
  while (i < s.size() && word(static_cast<unsigned char>(s[i]))) {
    if (static_cast<unsigned char>(s[i]) < 128) {
      ++i;
      continue;
    }
    const auto tail = std::string_view(s).substr(i);
    if (::quesail::sql::detail::clickHouseSpaceWidth(tail) ||
        ::quesail::sql::detail::clickHouseRegion(s, i)) break;
    const auto width = utf8CharacterBytes(tail, false);
    if (!width) break;
    i += width;
  }
}

bool scanClickHouseToken(Compilation &c, const std::string &s, std::size_t &i,
                         std::size_t start, bool recoverSymbols,
                         ::quesail::sql::detail::ClickHouseNumberContext &clickHouseNumbers,
                         std::optional<std::size_t> &unfinishedIdentifier,
                         const EmitFn &emit) {
  using Kind = ::quesail::sql::detail::ClickHouseRegionKind;
  if (static_cast<unsigned char>(s[i]) >= 128) {
    if (const auto width = ::quesail::sql::detail::clickHouseSpaceWidth(std::string_view(s).substr(i))) {
      i += width;
      return true;
    }
  }
  if (s[i] == '.' && clickHouseNumbers.afterValue) {
    ++i;
    emit(TokenKind::Symbol, start, s.substr(start, i - start));
    return true;
  }
  if (const auto numeric = ::quesail::sql::detail::clickHouseNumber(s, start, clickHouseNumbers)) {
    i = numeric->end;
    if (!numeric->valid) {
      c.report(DiagnosticCode::LexicalError, {start, i},
               "invalid ClickHouse numeric literal or digit separator");
      return true;
    }
    // Unlike MySQL's binary strings, unquoted 0x and 0b constants are
    // numeric. Keep their original spelling in the source range only.
    auto value = s.substr(start, i - start);
    value.erase(std::remove(value.begin(), value.end(), '_'), value.end());
    if (numeric->base != 10) {
      std::uint64_t integer = 0;
      const auto end = value.data() + value.size();
      const auto parsed = std::from_chars(value.data() + 2, end, integer, int(numeric->base));
      if (parsed.ec != std::errc{} || parsed.ptr != end) {
        c.report(DiagnosticCode::UnsupportedSyntax, {start, i},
                 "ClickHouse based integer exceeds the local UInt64 literal range");
        return true;
      }
      value = std::to_string(integer);
    }
    emit(TokenKind::Number, start, std::move(value));
    return true;
  }
  const auto region = ::quesail::sql::detail::clickHouseRegion(s, start);
  if (!region) {
    if (static_cast<unsigned char>(s[i]) >= 128) {
      // Retain complete characters in the private completion copy so the
      // caret can replace a bare prefix by a quoted identifier.
      if (recoverSymbols) scanClickHouseIdentifierPrefix(s, i);
      if (i == start) i += std::max<std::size_t>(1, utf8CharacterBytes(std::string_view(s).substr(i), false));
      if (recoverSymbols) emit(TokenKind::Word, start, s.substr(start, i - start));
      else c.report(DiagnosticCode::LexicalError, {start, i},
                    "ClickHouse identifiers with non-ASCII characters must be quoted");
      return true;
    }
    if (s[i] != '$') return false;
    ++i;
    while (i < s.size() && (::quesail::sql::detail::clickHouseWordByte(s[i]) || s[i] == '$')) ++i;
    emit(i == start + 1 ? TokenKind::Symbol : TokenKind::Word, start, s.substr(start, i - start));
    return true;
  }
  i = region->end;
  if (!region->closed) {
    if (region->kind == Kind::Identifier) unfinishedIdentifier = start;
    c.report(DiagnosticCode::LexicalError, {start, i},
             region->kind == Kind::BlockComment ? "unterminated block comment" :
             region->delimiter == 1 ? "unterminated quoted token" : "unterminated quoted SQL token");
  } else if (region->kind == Kind::InvalidHash) {
    c.report(DiagnosticCode::LexicalError, {start, i},
             "ClickHouse hash comments require a space or exclamation mark");
  } else if (region->kind == Kind::BlockComment || region->kind == Kind::LineComment) {
    emit(TokenKind::Comment, start, s.substr(start, i - start));
  } else {
    const auto payload = std::string_view(s).substr(start + region->delimiter, i - start - 2 * region->delimiter);
    std::string value;
    if (!region->escaped) value.assign(payload);
    else if (!::quesail::sql::detail::decodeClickHouseQuoted(payload, s[start], value)) {
      c.report(DiagnosticCode::LexicalError, {start, i}, "invalid ClickHouse escape sequence");
      return true;
    }
    emit(region->kind == Kind::Identifier ? TokenKind::Identifier : TokenKind::String, start, std::move(value));
  }
  return true;
}

void scanDdlCommentTokens(Compilation &c, bool recoverSymbols, std::size_t body,
                          std::string_view payload, bool partition) {
  auto options = c.options;
  options.limits.tokens -= c.tokens.size() + (partition ? 1 : 0);
  Compilation fragment(c.dialect, std::string(payload), std::move(options), c.source.name());
  compiler::lex(fragment, false, recoverSymbols);
  for (const auto &diagnostic : fragment.diagnostics)
    c.report(diagnostic.code, {body + diagnostic.range.begin, body + diagnostic.range.end},
             diagnostic.message);
  if (!c.diagnostics.empty()) return;
  for (auto &token : fragment.tokens) {
    if (token.kind == TokenKind::End) break;
    if (token.kind == TokenKind::Comment || (token.kind == TokenKind::Symbol && token.value == ";")) {
      c.report(DiagnosticCode::UnsupportedSyntax, {body + token.range.begin, body + token.range.end},
               "comments and statement separators are not allowed inside a DDL feature comment");
      return;
    }
    token.range.begin += body;
    token.range.end += body;
    c.tokens.push_back(std::move(token));
  }
}

void scanMysqlPartitionComment(Compilation &c, const std::string &s, std::size_t &i,
                               bool recoverSymbols) {
  const auto begin = i;
  const auto body = begin + 8;
  const auto end = s.find("*/", body);
  if (end == std::string::npos) {
    i = s.size();
    c.report(DiagnosticCode::LexicalError, {begin, i}, "unterminated MySQL partition comment");
    return;
  }
  i = end + 2;
  const auto payload = std::string_view(s).substr(body, end - body);
  const auto first = payload.find_first_not_of(" \t\r\n");
  if (!c.options.mySqlAtLeast(5, 1) || first == std::string_view::npos ||
      asciiUpper(payload.substr(first, 9)) != "PARTITION" || payload.find("/*") != std::string_view::npos) {
    c.report(DiagnosticCode::UnsupportedSyntax, {begin, i}, "unsupported MySQL executable comment");
    return;
  }
  // Explicit boundaries let only CREATE TABLE consume this production.
  // Never splice the content into an arbitrary query or split it into statements.
  if (c.options.limits.tokens - c.tokens.size() < 2) {
    c.report(DiagnosticCode::ResourceLimit, {begin, i}, "token limit exceeded");
    return;
  }
  c.tokens.push_back({TokenKind::Symbol, {begin, body}, "/*!50100"});
  scanDdlCommentTokens(c, recoverSymbols, body, payload, true);
  if (c.diagnostics.empty()) c.tokens.push_back({TokenKind::Symbol, {end, i}, "*/"});
}

void scanTidbFeatureComment(Compilation &c, const std::string &s, std::size_t &i,
                            bool isTiDb, bool recoverSymbols, const EmitFn &emit) {
  const auto begin = i;
  const auto end = s.find("*/", i + 4);
  if (end == std::string::npos) {
    i = s.size();
    c.report(DiagnosticCode::LexicalError, {begin, i}, "unterminated TiDB feature comment");
    return;
  }
  auto body = i + 4;
  i = end + 2;
  const auto unsupported = [&] {
    c.report(DiagnosticCode::UnsupportedSyntax, {begin, i},
             "TiDB feature comment needs a supported TiDB DDL option");
  };
  if (!isTiDb) {
    // Other MySQL-compatible servers treat TiDB feature comments as inert.
    emit(TokenKind::Comment, begin, s.substr(begin, i - begin));
    return;
  }
  std::string_view tag;
  if (body < end && s[body] == '[') {
    const auto close = s.find(']', body + 1);
    if (close == std::string::npos || close >= end) {
      unsupported();
      return;
    }
    tag = std::string_view(s).substr(body + 1, close - body - 1);
    body = close + 1;
  }
  const auto payload = std::string_view(s).substr(body, end - body);
  const auto first = payload.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) {
    unsupported();
    return;
  }
  const auto wordEnd = payload.find_first_of(" \t\r\n(=", first);
  const auto kw = asciiUpper(std::string(payload.substr(first, wordEnd - first)));
  const bool clustering = kw == "CLUSTERED" || kw == "NONCLUSTERED";
  const bool supported =
      (tag == "auto_rand" && kw == "AUTO_RANDOM") ||
      (tag == "clustered_index" && clustering) ||
      (tag == "placement" && kw == "PLACEMENT") ||
      (tag == "affinity" && (kw == "AFFINITY" || kw == "AFFINITY_POLICY")) ||
      (tag == "ttl" && (kw == "TTL" || kw == "TTL_ENABLE" || kw == "TTL_JOB_INTERVAL")) ||
      (tag.empty() && (kw == "SHARD_ROW_ID_BITS" || kw == "PRE_SPLIT_REGIONS" ||
                       kw == "AUTO_RANDOM_BASE" || kw == "PLACEMENT" ||
                       kw == "AUTO_RANDOM" || clustering));
  if (!supported || payload.find("/*") != std::string_view::npos) {
    unsupported();
    return;
  }
  scanDdlCommentTokens(c, recoverSymbols, body, payload, false);
}

bool scanPostgresOperator(Compilation &c, const std::string &s, std::size_t &i,
                          std::size_t &trailingSignsEnd) {
  const bool crate = c.options.extension == SqlExtension::CrateDb;
  if (i < trailingSignsEnd) {
    ++i;
    return true;
  }
  constexpr std::string_view custom = "~!@#%^&|`?";
  constexpr std::string_view ordinary = "+-*/<=>";
  auto end = i;
  auto lastNonSign = i;
  bool keepsTrailingSigns = false;
  while (end < s.size()) {
    const auto ch = s[end];
    const bool customCharacter = custom.find(ch) != std::string_view::npos;
    if ((crate && ch == '?') ||
        (c.options.extension == SqlExtension::DuckDb && s[i] == '@' && end == i + 1 && ch == '-') ||
        (c.options.extension == SqlExtension::OpenGauss && ch == '?' && end >= i + 2 && s[end - 2] == '|' && s[end - 1] == '|') ||
        (c.options.extension == SqlExtension::OpenGauss && s[i] == '?' && end == i + 1 && s.compare(end, 2, "||") == 0) ||
        (!customCharacter && ordinary.find(ch) == std::string_view::npos) ||
        s.compare(end, 2, "--") == 0 || s.compare(end, 2, "/*") == 0)
      break;
    if ((end & 4095u) == 0) checkStop(c);
    ++end;
    if (ch != '+' && ch != '-') lastNonSign = end;
    keepsTrailingSigns |= customCharacter;
  }
  if (end == i) return false;
  trailingSignsEnd = end;
  i = keepsTrailingSigns ? end : std::max(i + 1, lastNonSign);
  return true;
}

void scanSparkNumber(Compilation &c, const std::string &s, std::size_t &i,
                     const EmitFn &emit) {
  const auto start = i;
  const bool hive = c.options.extension == SqlExtension::Hive;
  const auto takeDigits = [&] {
    while (i < s.size() && digit(static_cast<unsigned char>(s[i]))) {
      if ((i & 4095u) == 0) checkStop(c);
      ++i;
    }
  };
  takeDigits();
  const auto integerEnd = i;
  const bool dot = i < s.size() && s[i] == '.';
  if (dot) {
    ++i;
    takeDigits();
  }
  const auto exponentStart = i;
  if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
    ++i;
    if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
    const auto firstDigit = i;
    takeDigits();
    if (i == firstDigit) i = exponentStart;
  }
  const auto suffix = sparkNumericSuffix(std::string_view(s).substr(i), !dot && i == exponentStart, hive);
  const auto end = i + suffix;
  if (dot && !hive && end < s.size() && word(static_cast<unsigned char>(s[end]))) {
    // Spark requires a boundary after a decimal. Leave the dot for field access.
    i = integerEnd;
    if (i == start) {
      ++i;
      emit(TokenKind::Symbol, start, s.substr(start, i - start));
    } else {
      emit(TokenKind::Number, start, s.substr(start, i - start));
    }
    return;
  }
  i = end;
  if (!dot && i < s.size() && word(static_cast<unsigned char>(s[i])) &&
      std::string_view(s).substr(start, i - start).find_first_of("+-") == std::string_view::npos) {
    while (i < s.size() && word(static_cast<unsigned char>(s[i]))) {
      if ((i & 4095u) == 0) checkStop(c);
      ++i;
    }
    emit(TokenKind::Word, start, s.substr(start, i - start));
    return;
  }
  emit(TokenKind::Number, start, s.substr(start, i - start));
}

void scanPostgresBitString(Compilation &c, const std::string &s, std::size_t &i,
                           std::size_t start, const EmitFn &emit) {
  // PostgreSQL X'F' is four bits, not a byte. Newline-separated
  // continuations inherit the base of the first segment.
  const bool hex = s[start] == 'x' || s[start] == 'X';
  std::string literal = hex ? "X'" : "B'";
  ++i;
  for (;;) {
    ++i; // opening quote
    while (i < s.size() && s[i] != '\'') {
      if ((i & 4095u) == 0) checkStop(c);
      const auto ch = s[i++];
      if (hex ? !cqlHex(ch) : ch != '0' && ch != '1') {
        c.report(DiagnosticCode::LexicalError, {i - 1, i},
                 c.options.extension == SqlExtension::CockroachDb ? "CockroachDB 位串只允许 0 和 1" :
                 hex ? "invalid PostgreSQL hexadecimal digit" : "invalid PostgreSQL bit digit");
        while (i < s.size() && s[i] != '\'') {
          if ((i & 4095u) == 0) checkStop(c);
          ++i;
        }
        if (i < s.size()) ++i;
        return;
      }
      literal.push_back(ch);
    }
    if (i == s.size()) {
      c.report(DiagnosticCode::LexicalError, {start, i},
               c.options.extension == SqlExtension::CockroachDb ? "CockroachDB 位串未闭合" : "unterminated PostgreSQL bit string");
      return;
    }
    ++i;
    const auto next = postgresStringContinuation(s, i);
    if (!next) break;
    i = *next;
  }
  literal.push_back('\'');
  emit(TokenKind::BinaryLiteral, start, std::move(literal));
}

void scanFirebirdBinaryString(Compilation &c, const std::string &s, std::size_t &i,
                              std::size_t start, const EmitFn &emit) {
  const bool segmented = featureStatus(c.dialect, c.options, SqlFeature::FirebirdSegmentedStrings) ==
      FeatureStatus::Available;
  ++i; // X prefix
  std::string digits;
  for (;;) {
    const auto quote = i++;
    const auto previousSize = digits.size();
    while (i < s.size() && s[i] != '\'') {
      if ((i & 4095u) == 0) checkStop(c);
      const auto ch = s[i++];
      if (ch == ' ') {
        if (segmented) continue;
        c.report(DiagnosticCode::UnsupportedVersion, {i - 1, i},
                 "spaces in Firebird binary literals require Firebird 5 or later");
        return;
      }
      if (std::string_view("0123456789ABCDEFabcdef").find(ch) == std::string_view::npos) {
        c.report(DiagnosticCode::LexicalError, {i - 1, i},
                 "expected a hexadecimal digit in the Firebird binary literal");
        return;
      }
      digits += ch;
    }
    if (i == s.size()) {
      c.report(DiagnosticCode::LexicalError, {quote, i}, "unterminated Firebird binary literal");
      return;
    }
    ++i;
    if ((digits.size() - previousSize) % 2) {
      c.report(DiagnosticCode::LexicalError, {quote, i},
               "each Firebird binary string segment requires an even number of hexadecimal digits");
      return;
    }
    if (digits.size() / 2 > 32765) {
      c.report(DiagnosticCode::ResourceLimit, {start, i}, "Firebird binary literal exceeds 32765 bytes");
      return;
    }
    const auto next = firebirdStringContinuation(s, i);
    if (!next) break;
    if (!segmented) {
      c.report(DiagnosticCode::UnsupportedVersion, {*next, *next + 1},
               "Firebird binary string continuations require Firebird 5 or later");
      return;
    }
    i = *next;
  }
  emit(TokenKind::BinaryLiteral, start, asciiUpper(digits));
}

bool unicodeQuoteAt(const std::string &s, std::size_t position) {
  return position + 2 < s.size() && (s[position] == 'u' || s[position] == 'U') &&
      s[position + 1] == '&' && (s[position + 2] == '\'' || s[position + 2] == '"');
}

std::size_t scanUnicodeTriviaEnd(Compilation &c, const std::string &s, bool monetDb,
                                 std::size_t position, bool continuingH2Text) {
  while (position < s.size()) {
    if ((position & 4095u) == 0) checkStop(c);
    if (space(static_cast<unsigned char>(s[position]))) {
      ++position;
    } else if ((!continuingH2Text && s.compare(position, 2, "--") == 0) ||
               (monetDb ? s[position] == '#' : s.compare(position, 2, "//") == 0)) {
      position = s.find_first_of("\r\n", position + 1);
      if (position == std::string::npos) return s.size();
    } else if (s.compare(position, 2, "/*") == 0) {
      position += 2;
      std::size_t depth = 1;
      while (position < s.size() && depth) {
        if ((position & 4095u) == 0) checkStop(c);
        if (s.compare(position, 2, "/*") == 0) {
          ++depth;
          position += 2;
        } else if (s.compare(position, 2, "*/") == 0) {
          --depth;
          position += 2;
        } else ++position;
      }
    } else break;
  }
  return position;
}

} // namespace lexer_scanners

std::optional<std::size_t> utf8LiteralCharacters(std::string_view bytes) {
  std::size_t characters = 0;
  while (!bytes.empty()) {
    const auto count = lexer_scanners::utf8CharacterBytes(bytes, true);
    if (!count) return {};
    bytes.remove_prefix(count);
    ++characters;
  }
  return characters;
}

bool mySqlBinaryLiteralHasValidUtf8(std::string_view literal, bool allowFourBytes) {
  if (literal.size() > 16 * 1024 || !mySqlBinaryLiteral(literal)) return true;
  const bool quoted = literal[1] == '\'';
  const bool bits = literal[0] == 'b' || literal[0] == 'B' || literal[1] == 'b';
  auto digits = literal.substr(2, literal.size() - 2 - std::size_t(quoted));
  const std::size_t unit = bits ? 8 : 2;
  const unsigned radix = bits ? 2 : 16;
  std::string bytes;
  bytes.reserve((digits.size() + unit - 1) / unit);
  auto count = digits.size() % unit;
  if (!count) count = unit;
  while (!digits.empty()) {
    unsigned value = 0;
    for (const unsigned char ch : digits.substr(0, count)) {
      const auto nibble = ch <= '9' ? ch - '0' : (ch | 32) - 'a' + 10;
      value = value * radix + unsigned(nibble);
    }
    bytes.push_back(static_cast<char>(value));
    digits.remove_prefix(count);
    count = unit;
  }
  for (std::string_view data = bytes; !data.empty();) {
    const auto width = lexer_scanners::utf8CharacterBytes(data, true);
    if (!width || (!allowFourBytes && width == 4)) return false;
    data.remove_prefix(width);
  }
  return true;
}

} // namespace quesail::sql::compiler
