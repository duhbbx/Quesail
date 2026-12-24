// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/alternative_quote.hpp"
#include "quesail/sql/clickhouse_lexical.hpp"
#include "quesail/sql/client_line.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/firebird_terminator.hpp"
#include "quesail/sql/sqlserver_control.hpp"
#include "quesail/sql/warehouse_quoted_token.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>

namespace quesail::sql::compiler::lexer_bridge {
namespace {

std::string_view tokenSlice(std::string_view source, const BridgeToken &token) noexcept {
  return source.substr(token.begin, token.end - token.begin);
}

unsigned char asciiUpperChar(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') ? static_cast<unsigned char>(c - ('a' - 'A')) : c;
}

} // namespace

bool isAsciiSpace(unsigned char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

bool isAllAsciiSpace(std::string_view text) noexcept {
  return std::all_of(text.begin(), text.end(), [](char c) {
    return isAsciiSpace(static_cast<unsigned char>(c));
  });
}

bool isWordStart(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 128;
}

bool isWordPart(unsigned char c) noexcept {
  return isWordStart(c) || (c >= '0' && c <= '9') || c == '$';
}

std::string toAsciiUpper(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](char c) {
    return static_cast<char>(asciiUpperChar(static_cast<unsigned char>(c)));
  });
  return out;
}

bool iequalsAscii(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (asciiUpperChar(static_cast<unsigned char>(a[i])) !=
        asciiUpperChar(static_cast<unsigned char>(b[i])))
      return false;
  }
  return true;
}

std::string_view trimAsciiSpace(std::string_view text) noexcept {
  while (!text.empty() && isAsciiSpace(static_cast<unsigned char>(text.front())))
    text.remove_prefix(1);
  while (!text.empty() && isAsciiSpace(static_cast<unsigned char>(text.back())))
    text.remove_suffix(1);
  return text;
}

std::size_t skipUtf8Bom(std::string_view source) noexcept {
  return source.substr(0, 3) == "\xEF\xBB\xBF" ? 3 : 0;
}

std::size_t lineEnd(std::string_view source, std::size_t begin) noexcept {
  return detail::clientLineEnd(source, begin);
}

LexicalFlags flagsForProfile(DialectProfile profile) {
  return lexical::flagsForProfile(profile);
}

std::size_t scanLineComment(std::string_view source, std::size_t pos,
                            const LexicalFlags &flags) {
  return lexical::scanLineComment(source, pos, flags);
}

lexical::ScanResult scanBlockComment(std::string_view source, std::size_t pos,
                                     bool nestedComments) {
  return lexical::scanBlockComment(source, pos, nestedComments);
}

lexical::ScanResult scanDollarQuote(std::string_view source, std::size_t pos,
                                    bool doubleDollarOnly) {
  return lexical::scanDollarQuote(source, pos, doubleDollarOnly);
}

lexical::ScanResult scanQuotedToken(std::string_view source, std::size_t pos,
                                    const LexicalFlags &flags,
                                    bool bracketIdentOverride) {
  return lexical::scanQuotedToken(source, pos, flags, bracketIdentOverride);
}

AlternativeQuoteResult scanAlternativeQuote(std::string_view source, std::size_t pos,
                                            bool oracleSyntax) {
  if (pos >= source.size()) return {};
  const auto delimiter = detail::alternativeQuoteOffset(source.substr(pos), oracleSyntax);
  if (!delimiter) return {};
  const auto quote = detail::alternativeQuote(source.substr(pos), delimiter);
  const auto payloadBegin = pos + quote.payloadOffset;
  const auto close = source.find(quote.terminator, payloadBegin);
  if (close == std::string_view::npos) {
    return {true, false, payloadBegin, source.size(), source.size()};
  }
  return {true, true, payloadBegin, close, close + quote.terminator.size()};
}

std::size_t scanMultiCharOperator(std::string_view source, std::size_t pos,
                                  DialectProfile profile) {
  return lexical::scanMultiCharOperator(source, pos, profile);
}

BridgeLexResult lexForClient(std::string_view source, DialectProfile profile,
                             ClientLineCallback lineSkipper, void *userData) {
  BridgeLexResult out;
  const auto first = skipUtf8Bom(source);
  std::size_t i = first;
  const auto flags = flagsForProfile(profile);
  const bool clickHouse = profile.extension == SqlExtension::ClickHouse;
  const bool h2 = profile.dialect == Dialect::H2;
  bool h2BracketIdentifiers = profile.extension == SqlExtension::H2MsSqlServer;
  std::size_t h2Words = 0;
  std::string_view h2Mode;
  bool h2ModePrefix = true;
  bool h2ModeAssignment = false;
  detail::ClickHouseNumberContext clickHouseNumbers;

  auto emit = [&](BridgeTokenKind kind, std::size_t start) {
    if (clickHouse && kind != BridgeTokenKind::Comment) {
      clickHouseNumbers.observe(
          kind == BridgeTokenKind::Word || kind == BridgeTokenKind::Identifier ||
              kind == BridgeTokenKind::Number,
          kind == BridgeTokenKind::Symbol ? source.substr(start, i - start)
                                          : std::string_view{});
    }
    if (!lineSkipper) {
      out.tokens.push_back({kind, start, i, h2BracketIdentifiers});
    }
    if (!h2 || kind == BridgeTokenKind::Comment) return;
    auto token = source.substr(start, i - start);
    if (kind == BridgeTokenKind::Symbol && token == ";") {
      if (h2ModePrefix && !h2Mode.empty()) {
        if (const auto mode = h2ModeExtension(h2Mode))
          h2BracketIdentifiers = *mode == SqlExtension::H2MsSqlServer;
      }
      h2Words = 0;
      h2Mode = {};
      h2ModePrefix = true;
      h2ModeAssignment = false;
      return;
    }
    if (!h2ModePrefix) return;
    ++h2Words;
    if (h2Words == 1) {
      h2ModePrefix = kind == BridgeTokenKind::Word && iequalsAscii(token, "SET");
    } else if (h2Words == 2) {
      h2ModePrefix = kind == BridgeTokenKind::Word && iequalsAscii(token, "MODE");
    } else if (h2Words == 3 &&
               ((kind == BridgeTokenKind::Symbol && token == "=") ||
                (kind == BridgeTokenKind::Word && iequalsAscii(token, "TO")))) {
      h2ModeAssignment = true;
    } else if (h2Words == (h2ModeAssignment ? 4u : 3u) &&
               (kind == BridgeTokenKind::Word || kind == BridgeTokenKind::Identifier)) {
      if (kind == BridgeTokenKind::Identifier) {
        token.remove_prefix(1);
        if (!token.empty()) token.remove_suffix(1);
      }
      h2Mode = token;
    } else {
      h2ModePrefix = false;
    }
  };

  const bool google = profile.dialect == Dialect::GoogleSql;
  const bool impala = profile.dialect == Dialect::Impala;
  const bool warehouse = google || profile.dialect == Dialect::SparkSql || impala;

  while (i < source.size()) {
    if (lineSkipper && (i == first || source[i - 1] == '\n')) {
      const auto newline = source.find('\n', i);
      auto end = newline == std::string_view::npos ? source.size() : newline;
      if (end > i && source[end - 1] == '\r') --end;
      if (end > i && lineSkipper(userData, i, end)) {
        i = newline == std::string_view::npos ? source.size() : newline + 1;
        continue;
      }
    }
    if (isAsciiSpace(static_cast<unsigned char>(source[i]))) {
      ++i;
      continue;
    }
    const auto start = i;
    if (clickHouse) {
      if (static_cast<unsigned char>(source[i]) >= 128) {
        if (const auto width = detail::clickHouseSpaceWidth(source.substr(i))) {
          i += width;
          continue;
        }
      }
      if (const auto number = detail::clickHouseNumber(source, start, clickHouseNumbers)) {
        i = number->end;
        emit(BridgeTokenKind::Number, start);
        continue;
      }
      using Kind = detail::ClickHouseRegionKind;
      if (const auto region = detail::clickHouseRegion(source, start)) {
        i = region->end;
        if (!region->closed) {
          out.diagnostics.push_back(
              {start, region->kind == Kind::BlockComment
                          ? BridgeDiagKind::UnterminatedBlockComment
                          : BridgeDiagKind::UnterminatedQuote});
        }
        if (region->kind == Kind::InvalidHash) {
          out.diagnostics.push_back({start, BridgeDiagKind::InvalidClickHouseHash});
          emit(BridgeTokenKind::Symbol, start);
        } else if (region->kind == Kind::Identifier) {
          emit(BridgeTokenKind::Identifier, start);
        } else if (region->kind == Kind::String) {
          emit(BridgeTokenKind::String, start);
        } else {
          emit(BridgeTokenKind::Comment, start);
        }
        continue;
      }
      if (source[i] == '$') {
        ++i;
        while (i < source.size() && (detail::clickHouseWordByte(source[i]) || source[i] == '$'))
          ++i;
        emit(i == start + 1 ? BridgeTokenKind::Symbol : BridgeTokenKind::Word, start);
        continue;
      }
    }
    if (warehouse) {
      if (const auto quoted = detail::warehouseQuotedToken(source, i, google, !impala)) {
        i = quoted->end;
        if (!quoted->closed)
          out.diagnostics.push_back({start, BridgeDiagKind::UnterminatedQuote});
        emit(quoted->identifier ? BridgeTokenKind::Identifier : BridgeTokenKind::String, start);
        continue;
      }
    }
    if (const auto commentEnd = lexical::scanLineComment(source, i, flags); commentEnd > i) {
      i = commentEnd;
      emit(BridgeTokenKind::Comment, start);
    } else if (const auto block = scanBlockComment(source, i, flags.nestedComments);
               block.matched) {
      i = block.end;
      if (!block.closed)
        out.diagnostics.push_back({start, BridgeDiagKind::UnterminatedBlockComment});
      emit(BridgeTokenKind::Comment, start);
    } else if (const auto dollar = flags.dollarQuoting
                                       ? scanDollarQuote(source, i, flags.doubleDollarOnly)
                                       : lexical::ScanResult{};
               dollar.matched) {
      i = dollar.end;
      if (!dollar.closed)
        out.diagnostics.push_back({start, BridgeDiagKind::UnterminatedDollarQuote});
      emit(BridgeTokenKind::String, start);
    } else if (source[i] == '$' && flags.dollarQuoting) {
      ++i;
      emit(BridgeTokenKind::Symbol, start);
    } else if (const auto quoted = lexical::scanQuotedToken(source, i, flags, h2BracketIdentifiers);
               quoted.matched) {
      i = quoted.end;
      if (!quoted.closed)
        out.diagnostics.push_back({start, BridgeDiagKind::UnterminatedQuote});
      emit(quoted.isString ? BridgeTokenKind::String : BridgeTokenKind::Identifier, start);
    } else if (const auto alt = flags.alternativeQuote
                                    ? scanAlternativeQuote(source, i, flags.alternativeQuoteOracle)
                                    : AlternativeQuoteResult{};
               alt.matched) {
      i = alt.end;
      if (!alt.closed)
        out.diagnostics.push_back({start, BridgeDiagKind::UnterminatedAlternativeQuote});
      emit(BridgeTokenKind::String, start);
    } else if (profile.dialect == Dialect::SQLServer && source[i] == '@') {
      ++i;
      while (i < source.size() &&
             (isWordPart(static_cast<unsigned char>(source[i])) ||
              source[i] == '@' || source[i] == '#'))
        ++i;
      emit(i == start + 1 ? BridgeTokenKind::Symbol : BridgeTokenKind::Word, start);
    } else if (profile.dialect == Dialect::SQLServer && source[i] == '#') {
      ++i;
      if (i < source.size() && source[i] == '#') ++i;
      const auto name = i;
      while (i < source.size() && isWordPart(static_cast<unsigned char>(source[i]))) ++i;
      emit(i == name ? BridgeTokenKind::Symbol : BridgeTokenKind::Word, start);
    } else if (clickHouse && static_cast<unsigned char>(source[i]) >= 128) {
      ++i;
      while (i < source.size() && (static_cast<unsigned char>(source[i]) & 0xc0) == 0x80) ++i;
      emit(BridgeTokenKind::Symbol, start);
    } else if (isWordStart(static_cast<unsigned char>(source[i])) ||
               (isInterSystemsSql(profile.dialect) && source[i] == '%' &&
                i + 1 < source.size() &&
                isWordStart(static_cast<unsigned char>(source[i + 1])))) {
      ++i;
      while (i < source.size() &&
             (isWordPart(static_cast<unsigned char>(source[i])) ||
              (profile.dialect == Dialect::Oracle && source[i] == '#')) &&
             (!clickHouse || static_cast<unsigned char>(source[i]) < 128))
        ++i;
      emit(BridgeTokenKind::Word, start);
    } else if (std::isdigit(static_cast<unsigned char>(source[i]))) {
      while (i < source.size() &&
             (std::isalnum(static_cast<unsigned char>(source[i])) || source[i] == '.'))
        ++i;
      emit(BridgeTokenKind::Number, start);
    } else {
      i = scanMultiCharOperator(source, i, profile);
      emit(BridgeTokenKind::Symbol, start);
    }
  }
  return out;
}

DelimiterDirective scanMySqlDelimiterDirective(std::string_view line,
                                               std::string_view currentDelimiter) {
  if (line.size() <= 9 || !iequalsAscii(line.substr(0, 9), "DELIMITER")) return {};
  if (!isAsciiSpace(static_cast<unsigned char>(line[9])) &&
      !detail::compactMySqlReset(line, currentDelimiter))
    return {};
  const auto value = trimAsciiSpace(line.substr(9));
  return {true, detail::supportedMySqlDelimiter(value), value};
}

bool isSupportedMySqlDelimiter(std::string_view value) {
  return detail::supportedMySqlDelimiter(value);
}

std::size_t mySqlGoWidth(std::string_view source, std::size_t pos) {
  return detail::mySqlGoWidth(source, pos);
}

PlSqlSlashDirective parsePlSqlUseSlashDirective(std::string_view line) {
  if (line.empty() || line.front() != '!') return {};
  std::istringstream command(toAsciiUpper(line));
  std::string operation, key, value, trailing;
  if ((command >> operation >> key >> value) && !(command >> trailing) &&
      operation == "!SET" && key == "PLSQLUSESLASH" &&
      (value == "TRUE" || value == "FALSE")) {
    return {true, value == "TRUE"};
  }
  return {};
}

bool isOracleSlashLine(std::string_view line, bool afterTerminator) {
  if (line.empty() || line.front() != '/') return false;
  const auto tail = line.find_first_not_of(" \t\r", 1);
  if (tail == std::string_view::npos) return true;
  if (!afterTerminator) return false;
  if (line.substr(tail, 2) == "--") return true;
  if (line.substr(tail, 2) != "/*") return false;
  const auto end = line.find("*/", tail + 2);
  return end != std::string_view::npos &&
         line.find_first_not_of(" \t\r", end + 2) == std::string_view::npos;
}

SqlServerGoLineKind classifySqlServerGoLine(std::string_view line) {
  switch (detail::classifyGoLine(line)) {
  case detail::GoLine::Separator: return SqlServerGoLineKind::Separator;
  case detail::GoLine::Unsupported: return SqlServerGoLineKind::Unsupported;
  case detail::GoLine::Other: return SqlServerGoLineKind::Other;
  }
  return SqlServerGoLineKind::Other;
}

bool isSqlServerGoLine(std::string_view line) {
  return detail::sqlServerGoLine(line);
}

FirebirdTermDirective scanFirebirdSetTerm(std::string_view source,
                                          std::size_t afterTerm,
                                          std::string_view currentDelimiter) {
  const auto res = detail::readFirebirdTerminator(source, afterTerm, currentDelimiter);
  FirebirdTermStatus status = FirebirdTermStatus::Ok;
  if (res.error == detail::FirebirdTerminatorError::MissingCurrent)
    status = FirebirdTermStatus::MissingCurrent;
  else if (res.error == detail::FirebirdTerminatorError::InvalidNext)
    status = FirebirdTermStatus::InvalidNext;
  return {res.next, res.end, status};
}

std::string stripOracleClientDelimiters(std::string_view source) {
  if (source.find(';') == std::string_view::npos) return std::string(source);
  const DialectProfile oracleProfile{Dialect::Oracle, SqlExtension::None};
  const auto parsed = lexForClient(source, oracleProfile);
  const auto &tokens = parsed.tokens;
  if (!parsed.diagnostics.empty()) return std::string(source);
  auto cursor = tokens.size();
  const auto previous = [&]() -> const BridgeToken * {
    while (cursor) {
      const auto &token = tokens[--cursor];
      if (token.kind != BridgeTokenKind::Comment) return &token;
    }
    return nullptr;
  };
  const auto symbol = [&](const BridgeToken *token, char c) {
    return token && token->kind == BridgeTokenKind::Symbol &&
           token->end == token->begin + 1 && source[token->begin] == c;
  };
  auto *last = previous();
  const BridgeToken *slash = nullptr;
  if (symbol(last, '/') && last->begin) {
    const auto line = source.find_last_of("\r\n", last->begin - 1);
    const auto end = lineEnd(source, last->begin);
    if (line == std::string_view::npos ||
        source.find_first_not_of(" \t", line + 1) != last->begin ||
        !isOracleSlashLine(source.substr(last->begin, end - last->begin), true))
      return std::string(source);
    slash = last;
    last = previous();
  }
  if (!symbol(last, ';')) return std::string(source);
  if (isCompoundPrefix(leadingKeywordWords(source, tokens), oracleProfile)) {
    std::string unit(source);
    if (slash) unit.erase(slash->begin, 1);
    return unit;
  }
  auto first = cursor;
  while (symbol(previous(), ';')) first = cursor;
  std::string result;
  result.reserve(source.size());
  result.append(source.substr(0, tokens[first].begin));
  auto offset = result.size();
  for (std::size_t i = first; i < tokens.size(); ++i) {
    const auto &token = tokens[i];
    if (!symbol(&token, ';') && &token != slash) continue;
    result.append(source.substr(offset, token.begin - offset));
    offset = token.end;
  }
  result.append(source.substr(offset));
  return result;
}

std::vector<std::string> leadingKeywordWords(std::string_view source,
                                             const std::vector<BridgeToken> &tokens,
                                             std::size_t maxCount) {
  std::vector<std::string> words;
  for (const auto &token : tokens) {
    if (token.kind == BridgeTokenKind::Comment) continue;
    words.push_back(toAsciiUpper(tokenSlice(source, token)));
    if (words.size() == maxCount) break;
  }
  return words;
}

bool isSimpleDmlPrefix(std::string_view text) noexcept {
  const auto at = text.find_first_not_of(" \t\r\n");
  if (at == std::string_view::npos || text.size() - at <= 6 ||
      !isAsciiSpace(static_cast<unsigned char>(text[at + 6])))
    return false;
  const auto head = text.substr(at, 6);
  return iequalsAscii(head, "INSERT") || iequalsAscii(head, "SELECT") ||
         iequalsAscii(head, "UPDATE") || iequalsAscii(head, "DELETE");
}

bool isFirebirdModulePrefix(const std::vector<std::string> &words) {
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

bool isCompoundPrefix(const std::vector<std::string> &words, DialectProfile profile) {
  if (words.empty()) return false;
  const auto &operation = words.front();
  const auto d = profile.dialect;
  const bool pgFamily = d == Dialect::PostgreSQL;
  const bool isNativeMySql = (d == Dialect::MySQL || d == Dialect::MariaDB) && profile.extension != SqlExtension::ClickHouse;
  if (d == Dialect::SapHana) {
    if (operation == "DO") return true;
    if (operation != "CREATE" && operation != "ALTER") return false;
    const std::size_t object =
        words.size() > 2 && words[1] == "OR" && words[2] == "REPLACE" ? 3u : 1u;
    return object < words.size() &&
           (words[object] == "PROCEDURE" || words[object] == "FUNCTION" ||
            words[object] == "TRIGGER");
  }
  if (pgFamily && operation == "DO") return true;
  if (d == Dialect::SparkSql && operation == "BEGIN" &&
      (words.size() < 2 || (words[1] != "TRANSACTION" && words[1] != "WORK")))
    return true;
  if ((pgFamily || d == Dialect::HsqlDb) && operation == "ALTER" &&
      words.size() > 2 && words[1] == "SPECIFIC" && words[2] == "ROUTINE")
    return true;
  if (d == Dialect::Firebird) return isFirebirdModulePrefix(words);
  if (d == Dialect::Oracle) {
    if (operation == "BEGIN" || operation == "DECLARE") return true;
    if (words.size() > 5 && words[0] == "<" && words[1] == "<" &&
        words[3] == ">" && words[4] == ">" &&
        (words[5] == "BEGIN" || words[5] == "DECLARE"))
      return true;
  }
  const bool alterMySqlEvent = isNativeMySql && operation == "ALTER";
  if (operation != "CREATE" &&
      !(d == Dialect::SQLServer && operation == "ALTER") &&
      !(d == Dialect::Teradata && operation == "REPLACE") &&
      !alterMySqlEvent)
    return false;
  for (std::size_t i = 1; i < words.size(); ++i) {
    const auto &kind = words[i];
    if (isNativeMySql && kind == "EVENT") return true;
    if (kind == "PROCEDURE" || (d == Dialect::SQLServer && kind == "PROC") ||
        kind == "FUNCTION" || kind == "TRIGGER" ||
        (d == Dialect::Teradata && kind == "MACRO") ||
        ((d == Dialect::Oracle || isNativeMySql || pgFamily) && kind == "PACKAGE") ||
        (d == Dialect::Oracle && kind == "TYPE"))
      return !alterMySqlEvent;
    if (kind == "TABLE" || kind == "VIEW" || kind == "INDEX" ||
        kind == "DATABASE" || kind == "SCHEMA")
      return false;
  }
  return false;
}

bool isCompoundDefinition(std::string_view source, DialectProfile profile) {
  if (profile.dialect == Dialect::H2) return false;
  const auto parsed = lexForClient(source, profile);
  return isCompoundPrefix(leadingKeywordWords(source, parsed.tokens), profile);
}

bool isCreateTrigger(std::string_view source, DialectProfile profile) {
  const auto parsed = lexForClient(source, profile);
  if (!parsed.diagnostics.empty()) return false;
  if (profile.dialect == Dialect::PostgreSQL) {
    auto token = parsed.tokens.begin();
    const auto eat = [&](std::string_view keyword) {
      while (token != parsed.tokens.end() && token->kind == BridgeTokenKind::Comment)
        ++token;
      if (token == parsed.tokens.end() || token->kind != BridgeTokenKind::Word)
        return false;
      if (!iequalsAscii(tokenSlice(source, *token), keyword)) return false;
      ++token;
      return true;
    };
    if (!eat("CREATE") || (eat("OR") && !eat("REPLACE"))) return false;
    if (!eat("CONSTRAINT")) eat("EVENT");
    return eat("TRIGGER");
  }
  bool first = true;
  int count = 0;
  for (const auto &t : parsed.tokens) {
    if (t.kind == BridgeTokenKind::Comment) continue;
    const auto text = tokenSlice(source, t);
    if (first) {
      if (!iequalsAscii(text, "CREATE")) return false;
      first = false;
      continue;
    }
    if (text == ";" || ++count > 40) return false;
    if (t.kind == BridgeTokenKind::Word && iequalsAscii(text, "TRIGGER")) return true;
  }
  return false;
}

bool isPackageDefinition(std::string_view source, DialectProfile profile) {
  if (profile.dialect != Dialect::Oracle && profile.dialect != Dialect::MariaDB) return false;
  const auto parsed = lexForClient(source, profile);
  const auto words = leadingKeywordWords(source, parsed.tokens);
  if (words.size() < 3 || words.front() != "CREATE") return false;
  std::size_t next = 1;
  if (words.size() > 3 && words[1] == "OR" && words[2] == "REPLACE") next += 2;
  if (next < words.size() &&
      (words[next] == "EDITIONABLE" || words[next] == "NONEDITIONABLE"))
    ++next;
  if (next < words.size() && words[next] == "FORCE") ++next;
  return words.size() > next + 1 && words[next] == "PACKAGE";
}

bool isPackageSpecification(std::string_view source, DialectProfile profile) {
  if (profile.dialect != Dialect::Oracle) return false;
  const auto parsed = lexForClient(source, profile);
  const auto words = leadingKeywordWords(source, parsed.tokens);
  if (words.size() < 3 || words.front() != "CREATE") return false;
  std::size_t next = 1;
  if (words.size() > 3 && words[1] == "OR" && words[2] == "REPLACE") next += 2;
  if (next < words.size() &&
      (words[next] == "EDITIONABLE" || words[next] == "NONEDITIONABLE"))
    ++next;
  if (next < words.size() && words[next] == "FORCE") ++next;
  return words.size() > next + 1 && words[next] == "PACKAGE" &&
         words[next + 1] != "BODY";
}

bool isPostgresAtomicStart(std::string_view source,
                           const std::vector<BridgeToken> &tokens,
                           std::size_t statementOffset,
                           std::size_t beginIndex) {
  auto look = beginIndex + 1;
  while (look < tokens.size() && tokens[look].kind == BridgeTokenKind::Comment) ++look;
  if (look == tokens.size() || tokens[look].kind != BridgeTokenKind::Word ||
      !iequalsAscii(tokenSlice(source, tokens[look]), "ATOMIC"))
    return false;
  auto first = std::lower_bound(
      tokens.begin(), tokens.end(), statementOffset,
      [](const BridgeToken &token, std::size_t offset) { return token.begin < offset; });
  const auto eat = [&](std::string_view word) {
    while (first != tokens.end() && first->kind == BridgeTokenKind::Comment) ++first;
    if (first == tokens.end() || first->kind != BridgeTokenKind::Word ||
        !iequalsAscii(tokenSlice(source, *first), word))
      return false;
    ++first;
    return true;
  };
  if (!eat("CREATE")) return false;
  if (eat("OR") && !eat("REPLACE")) return false;
  return eat("FUNCTION") || eat("PROCEDURE");
}

RoutineBoundaryResult scanPostgresRoutineEnd(std::string_view source,
                                             const std::vector<BridgeToken> &tokens,
                                             std::size_t firstIndex,
                                             std::size_t separatorIndex) {
  const auto next = [&](std::size_t i) {
    while (i < tokens.size() && tokens[i].kind == BridgeTokenKind::Comment) ++i;
    return i;
  };
  const auto text = [&](std::size_t i) { return tokenSlice(source, tokens[i]); };
  const auto word = [&](std::size_t i, std::string_view value) {
    return i < tokens.size() && tokens[i].kind == BridgeTokenKind::Word &&
           iequalsAscii(text(i), value);
  };
  if (!word(firstIndex, "CREATE")) return {};
  auto i = next(firstIndex + 1);
  if (word(i, "OR")) {
    i = next(i + 1);
    if (!word(i, "REPLACE")) return {};
    i = next(i + 1);
  }
  const bool function = word(i, "FUNCTION");
  if (!function && !word(i, "PROCEDURE")) return {};
  bool returnStartsExpression = false;
  bool singularReturn = false;
  std::size_t parentheses = 0;
  for (i = next(i + 1); i < separatorIndex; i = next(i + 1)) {
    if (text(i) == "(") {
      ++parentheses;
    } else if (text(i) == ")" && parentheses) {
      --parentheses;
    } else if (!parentheses && word(i, "BEGIN")) {
      return {};
    } else if (!parentheses && !function && word(i, "EXECUTE")) {
      const auto as = next(i + 1);
      if (as < separatorIndex && word(as, "AS")) {
        const auto role = next(as + 1);
        if (word(role, "OWNER") || word(role, "CALLER"))
          i = role;
        else if (word(role, "RESTRICTED") && word(next(role + 1), "CALLER"))
          i = next(role + 1);
      }
    } else if (!parentheses && function &&
               (word(i, "RETURNS") || word(i, "LANGUAGE"))) {
      returnStartsExpression = true;
    } else if (!parentheses && function && word(i, "RETURN")) {
      if (returnStartsExpression) return {};
      singularReturn = true;
    } else if (!parentheses && word(i, "EXECUTE") && word(next(i + 1), "AS")) {
      i = next(i + 1);
    } else if (!parentheses && (word(i, "AS") || word(i, "IS"))) {
      break;
    }
  }
  if (i >= separatorIndex) return {};
  const bool isClause = word(i, "IS");
  i = next(i + 1);
  if (singularReturn && isClause &&
      (word(i, "NOT") || word(i, "NULL") || word(i, "TRUE") || word(i, "FALSE") ||
       word(i, "DISTINCT") || word(i, "UNKNOWN")))
    return {};
  if (i >= separatorIndex || tokens[i].kind == BridgeTokenKind::String ||
      ((word(i, "E") || word(i, "N")) && i + 1 < separatorIndex &&
       tokens[i + 1].kind == BridgeTokenKind::String) ||
      (word(i, "U") && i + 2 < separatorIndex && text(i + 1) == "&" &&
       tokens[i + 2].kind == BridgeTokenKind::String))
    return {};

  std::size_t blocks = 0;
  std::size_t localBodies = 0;
  std::size_t headerParens = 0;
  bool statementStart = true;
  bool localHeader = false;
  bool branchStart = false;
  for (; i < tokens.size(); i = next(i + 1)) {
    if (text(i) == ";") {
      statementStart = true;
      localHeader = false;
      continue;
    }
    if (statementStart && text(i) == "/") break;
    if (statementStart && (word(i, "FUNCTION") || word(i, "PROCEDURE"))) {
      localHeader = true;
      headerParens = 0;
    }
    if (localHeader && text(i) == "(") ++headerParens;
    if (localHeader && text(i) == ")" && headerParens) --headerParens;
    if (localHeader && !headerParens && (word(i, "IS") || word(i, "AS"))) {
      if (!blocks) ++localBodies;
      localHeader = false;
      statementStart = true;
      continue;
    }
    if ((statementStart || branchStart) && word(i, "BEGIN")) {
      ++blocks;
      statementStart = true;
      continue;
    }
    if (statementStart && word(i, "END")) {
      auto end = next(i + 1);
      if (word(end, "IF") || word(end, "CASE") || word(end, "LOOP") ||
          word(end, "WHILE")) {
        i = end;
      } else {
        if (!blocks) break;
        if (end < tokens.size() && (tokens[end].kind == BridgeTokenKind::Word ||
                                    tokens[end].kind == BridgeTokenKind::Identifier))
          end = next(end + 1);
        if (end >= tokens.size() || text(end) != ";") break;
        if (--blocks == 0) {
          if (!localBodies)
            return {RoutineBoundaryStatus::Found, tokens[end].end};
          --localBodies;
        }
      }
    }
    statementStart = (statementStart || branchStart) && word(i, "DECLARE");
    branchStart = word(i, "THEN") || word(i, "ELSE") || word(i, "LOOP") ||
                  (i && text(i) == ">" && text(i - 1) == ">");
  }
  return {RoutineBoundaryStatus::Unterminated, 0};
}

bool isVerticaFunctionReturnEnd(std::string_view source,
                                const std::vector<BridgeToken> &tokens,
                                std::size_t statementOffset,
                                std::size_t separatorIndex) {
  auto first = std::lower_bound(
      tokens.begin(), tokens.end(), statementOffset,
      [](const BridgeToken &token, std::size_t offset) { return token.begin < offset; });
  const auto isWord = [&](const BridgeToken &token, std::string_view keyword) {
    return token.kind == BridgeTokenKind::Word &&
           iequalsAscii(tokenSlice(source, token), keyword);
  };
  const auto eat = [&](std::string_view keyword) {
    while (first != tokens.end() && first->kind == BridgeTokenKind::Comment) ++first;
    if (first == tokens.end() || !isWord(*first, keyword)) return false;
    ++first;
    return true;
  };
  if (!eat("CREATE")) return false;
  if (eat("OR") && !eat("REPLACE")) return false;
  if (!eat("FUNCTION")) return false;
  for (; first != tokens.end() && first->begin < tokens[separatorIndex].begin; ++first) {
    if (!isWord(*first, "AS")) continue;
    auto body = first + 1;
    while (body != tokens.end() && body->kind == BridgeTokenKind::Comment) ++body;
    if (body == tokens.end() || !isWord(*body, "BEGIN")) continue;
    first = body + 1;
    const auto terminator = tokens.begin() + static_cast<std::ptrdiff_t>(separatorIndex);
    if (!eat("RETURN") || first >= terminator ||
        std::any_of(first, terminator, [&](const BridgeToken &token) {
          return token.kind == BridgeTokenKind::Symbol && source[token.begin] == ';';
        }))
      return false;
    auto end = terminator + 1;
    while (end != tokens.end() && end->kind == BridgeTokenKind::Comment) ++end;
    return end != tokens.end() && isWord(*end, "END");
  }
  return false;
}

SqlServerBatchResult findSqlServerControlBatches(std::string_view source,
                                                 const std::vector<BridgeToken> &tokens) {
  SqlServerBatchResult result;
  std::size_t begin = skipUtf8Bom(source);
  std::size_t statement = begin;
  bool control = false;
  bool routine = false;
  std::optional<std::size_t> declaration;
  const auto finish = [&] {
    if (control) result.batchStarts.push_back(begin);
    else if (declaration) result.batchStarts.push_back(*declaration);
    declaration.reset();
  };
  std::string previous;
  const auto word = [&](std::size_t index) {
    while (index < tokens.size() && tokens[index].kind == BridgeTokenKind::Comment)
      ++index;
    return index < tokens.size() && tokens[index].kind == BridgeTokenKind::Word
               ? toAsciiUpper(tokenSlice(source, tokens[index]))
               : std::string{};
  };
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &token = tokens[i];
    if (token.kind == BridgeTokenKind::Comment) continue;
    const auto keyword = word(i);
    if (keyword == "GO" &&
        (!i || source.substr(tokens[i - 1].end, token.begin - tokens[i - 1].end)
                       .find_first_of("\r\n") != std::string_view::npos)) {
      const auto end = detail::sqlServerLineEnd(source, token.end);
      const auto action = detail::classifyGoLine(source.substr(token.begin, end - token.begin));
      if (action == detail::GoLine::Unsupported) {
        result.unsupportedGo = true;
        return result;
      }
      if (action == detail::GoLine::Separator) {
        finish();
        begin = statement = end;
        control = routine = false;
        previous.clear();
        continue;
      }
    }
    if (!control && !routine && (keyword == "CREATE" || keyword == "ALTER")) {
      auto kind = word(i + 1);
      if (kind == "OR" && word(i + 2) == "ALTER") kind = word(i + 3);
      routine = kind == "PROC" || kind == "PROCEDURE" || kind == "FUNCTION" ||
                kind == "TRIGGER";
    }
    if (!control && !routine && !keyword.empty()) {
      control = detail::sqlServerControlKeyword(
          keyword, previous,
          (keyword == "IF" || keyword == "BEGIN") ? word(i + 1) : std::string{});
    }
    if (!control && !routine && !declaration && keyword == "DECLARE") {
      const auto variable = word(i + 1);
      if (variable.size() > 1 && variable.front() == '@') declaration = statement;
    }
    if (token.kind == BridgeTokenKind::Symbol && source[token.begin] == ';')
      statement = token.end;
    previous = keyword;
  }
  finish();
  return result;
}

void FirebirdModuleTracker::word(std::string_view value, bool localDeclaration) noexcept {
  if (ended) return;
  if (!body) {
    body = value == "AS";
    return;
  }
  if (!depth && local == Local::None && localDeclaration) {
    local = Local::Signature;
  } else if (!depth && local == Local::Signature && value == "AS") {
    local = Local::Definition;
  } else if (value == "BEGIN" || (depth && value == "CASE")) {
    ++depth;
  } else if (value == "END" && depth && --depth == 0) {
    if (local == Local::Definition) local = Local::None;
    else ended = true;
  }
}

bool FirebirdModuleTracker::internalSemicolon() noexcept {
  if (!body || ended) return false;
  if (!depth && local == Local::Signature) local = Local::None;
  return true;
}

} // namespace quesail::sql::compiler::lexer_bridge
