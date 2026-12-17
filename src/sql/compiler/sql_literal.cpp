#include "quesail/sql/compiler/literal_facts.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/compiler/oracle_null_functions.hpp"
#include "sql_literal.hpp"
#include "quesail/sql/alternative_quote.hpp"
#include "sqlserver_dynamic.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {
std::optional<std::int64_t> exactSignedIntegerLiteral(const ModelStatement &q,
                                                      ExprId id, bool allowString) {
  if(!id || id>=q.expressions.size())return {};
  const auto *e=&q.expressions[id];std::string sign;
  if(e->kind==ExprKind::Unary && (e->value=="-" || e->value=="+") && e->operands.size()==1) {
    sign=e->value;e=&q.expressions.at(e->operands[0]);if(e->kind!=ExprKind::Number)return {};
  }
  if (e->kind != ExprKind::Number && !(allowString && e->kind == ExprKind::String)) return {};
  const auto text=sign+e->value;
  const auto start=!text.empty() && (text[0]=='-' || text[0]=='+')?1u:0u;
  if(text.size()<=start || text.size()>20 || text.find_first_not_of("0123456789",start)!=std::string::npos)return {};
  try{return std::stoll(text);}catch(const std::exception &){return {};}
}

std::optional<MySqlDecimalLiteral> mySqlDecimalLiteral(const ModelStatement &q, ExprId id) {
  if (!id || id >= q.expressions.size()) return {};
  const auto *e = &q.expressions[id];
  if (e->kind == ExprKind::Unary && (e->value == "-" || e->value == "+") && e->operands.size() == 1)
    e = &q.expressions.at(e->operands.front());
  if (e->kind != ExprKind::Number || e->value.size() > 66) return {};
  const std::string_view digits = e->value;
  const auto point = digits.find('.');
  if (point == std::string_view::npos || !point || point + 1 == digits.size() ||
      digits.substr(0, point).find_first_not_of("0123456789") != std::string_view::npos ||
      digits.find_first_not_of("0123456789", point + 1) != std::string_view::npos)
    return {};
  const auto scale = digits.size() - point - 1;
  if (scale > 30) return {};
  return MySqlDecimalLiteral{scale, digits.find_first_not_of("0.") != std::string_view::npos};
}

static std::optional<ExprId> mysqlLiteralChoice(const ModelStatement &q, const ModelExpression &call,
                                                std::string_view name) {
  const bool conditional = name == "IF";
  if ((!conditional && name != "IFNULL") || call.operands.size() != (conditional ? 3u : 2u)) return {};
  const auto left = call.operands[conditional ? 1 : 0], right = call.operands.back();
  std::optional<std::size_t> scale;
  for (const auto id : {left, right}) {
    if (q.expressions.at(id).kind == ExprKind::Null) continue;
    const auto decimal = mySqlDecimalLiteral(q, id);
    if (!decimal && !exactSignedIntegerLiteral(q, id)) return {};
    const auto current = decimal ? decimal->scale : 0u;
    if (scale && *scale != current) return {};
    scale = current;
  }
  if (!conditional) return q.expressions.at(left).kind == ExprKind::Null ? right : left;
  const auto test = call.operands.front();
  if (q.expressions.at(test).kind == ExprKind::Null) return right;
  if (auto value = exactSignedIntegerLiteral(q, test)) return *value ? left : right;
  if (auto decimal = mySqlDecimalLiteral(q, test)) return decimal->nonzero ? left : right;
  return {};
}

std::optional<std::size_t> sqlServerChoicePosition(const ModelStatement &q, const ModelExpression &call) {
  if (call.operands.size() < 3) return {};
  const auto *arg = &q.expressions.at(call.operands.front());
  if (arg->kind == ExprKind::Null) return 0;
  bool negative = false;
  if (arg->kind == ExprKind::Unary && (arg->value == "-" || arg->value == "+") && arg->operands.size() == 1) {
    negative = arg->value == "-";
    arg = &q.expressions.at(arg->operands.front());
  }
  // DECIMAL to INT truncates toward zero. Work directly on the digits,
  // without rounding a long fractional part to the next index.
  if (arg->kind != ExprKind::Number || arg->value.empty() || arg->value.size() > 39) return {};
  const std::string_view text = arg->value;
  const auto dot = text.find('.');
  if (text.find_first_not_of("0123456789.") != std::string_view::npos ||
      (dot != std::string_view::npos && text.find('.', dot + 1) != std::string_view::npos) ||
      text.size() - (dot != std::string_view::npos) > 38) return {};
  const auto digits = text.substr(0, dot);
  std::uint64_t magnitude = 0;
  if (!digits.empty() && std::from_chars(digits.data(), digits.data() + digits.size(), magnitude).ec != std::errc{})
    return {};
  if (magnitude > 2147483647ULL + negative) return {};
  if (negative || magnitude >= call.operands.size()) return 0;
  return static_cast<std::size_t>(magnitude);
}

static bool portableIntegerColumn(const ModelExpression &arg, const ModelProgram *model) {
  if (model && arg.kind == ExprKind::Name && arg.binding && !arg.localSymbol &&
      !arg.outputColumn && arg.extraOrEmpty().coalescedBindings.empty()) {
    const auto &type = model->types.get(arg.sqlType);
    return type.family == TypeFamily::Integer && type.unsignedInteger == false &&
           (type.bits == 16 || type.bits == 32 || type.bits == 64) && !type.structured &&
           !type.arrayDimensions && type.opaqueName.empty() && type.flavor.empty();
  }
  return false;
}

std::optional<std::int64_t> portableIntegerLiteral(const ModelStatement &q, ExprId id) {
  const auto n = exactSignedIntegerLiteral(q, id);
  if (!n || *n < -2147483647 || *n > 2147483647) return {};
  return n;
}

bool sqlServerIntegerChoices(const ModelStatement &q, const ModelExpression &call, const ModelProgram *model) {
  // Even an unselected arm can change the type or introduce a conversion
  // error. Never fold or translate by examining only the matching arm.
  bool typed = false;
  for (std::size_t i = 1; i < call.operands.size(); ++i) {
    const auto id = call.operands[i];
    if (q.expressions.at(id).kind == ExprKind::Null) continue;
    if (!portableIntegerColumn(q.expressions.at(id), model) && !portableIntegerLiteral(q, id)) return false;
    typed = true;
  }
  return typed;
}

std::optional<IntegerExtremum> integerExtremum(DialectProfile profile, const ModelStatement &q,
                                              const ModelExpression &call, const ModelProgram *model) {
  const auto policy = extremumNulls(profile);
  if (policy == ExtremumNulls::Unspecified) return {};
  if (call.kind != ExprKind::Call || call.name.size() != 1 || call.routineResolved ||
      (!call.nameQuoted.empty() && call.nameQuoted.front()) || call.distinct || call.extraOrEmpty().aggregateInputOrder ||
      call.extraOrEmpty().window || call.oracleOrEmpty().macroExpansion || call.oracleOrEmpty().collectionSubscript || call.operands.empty()) return {};
  const auto name = asciiUpper(call.name.front());
  if (!extremumName(profile, name)) return {};
  IntegerExtremum facts;
  bool hasNull = false, hasColumn = false;
  for (const auto id : call.operands) {
    const auto &term = q.expressions.at(id);
    if (term.kind == ExprKind::Null) hasNull = true;
    else if (policy == ExtremumNulls::Ignore && portableIntegerColumn(term, model)) hasColumn = true;
    else if (const auto n = portableIntegerLiteral(q, id)) {
      if (!facts.constant || (name == "LEAST" ? *n < *facts.constant : *n > *facts.constant))
        facts.constant = n;
    } else return {};
  }
  if (hasNull && policy == ExtremumNulls::NonNullOnly) return {};
  facts.hasValue = hasColumn || facts.constant.has_value();
  facts.resultIsNull = policy == ExtremumNulls::Propagate ? hasNull : !facts.hasValue;
  if (facts.resultIsNull || hasColumn) facts.constant.reset();
  return facts;
}

std::optional<LiteralNullResult> oracleLiteralNullResult(DialectProfile profile, const ModelStatement &q,
                                                         const ModelExpression &call) {
  if (profile.dialect != Dialect::Oracle || call.kind != ExprKind::Call || call.name.size() != 1 ||
      call.routineResolved || (!call.nameQuoted.empty() && call.nameQuoted.front()) ||
      call.oracleOrEmpty().macroExpansion || call.oracleOrEmpty().collectionSubscript || call.extraOrEmpty().window || call.distinct ||
      call.extraOrEmpty().aggregateInputOrder || call.operands.size() < 2) return {};
  const auto name = asciiUpper(call.name.front());
  if (!oracleNullFunctionName(profile, name)) return {};
  const bool compare = name == "NULLIF";
  if (compare && (call.operands.size() != 2 ||
      q.expressions.at(call.operands.front()).kind == ExprKind::Null)) return {};
  LiteralNullResult result;
  // Validate even a skipped COALESCE arm. It participates in type resolution
  // and may raise an error if evaluated early by a target planner.
  for (const auto id : call.operands) {
    if (q.expressions.at(id).kind == ExprKind::Null) continue;
    const auto n = portableIntegerLiteral(q, id);
    if (!n) return {};
    if (!result.value) result.value = n;
    else if (compare && result.value == n) result.value.reset();
  }
  return result;
}

std::optional<LiteralDecode> literalDecode(DialectProfile profile, const ModelStatement &q,
                                           const ModelExpression &call) {
  const bool dameng = profile.extension == SqlExtension::Dameng;
  if (profile.dialect != Dialect::Oracle || (!dameng && profile.extension != SqlExtension::None) ||
      call.kind != ExprKind::Call || call.name.size() != 1 || asciiUpper(call.name.front()) != "DECODE" ||
      (!call.nameQuoted.empty() && call.nameQuoted.front()) || call.routineResolved ||
      call.extraOrEmpty().window || call.distinct || call.oracleOrEmpty().macroExpansion || call.oracleOrEmpty().collectionSubscript ||
      call.operands.size() < 3 || (!dameng && call.operands.size() > 255)) return {};

  // Verify even the skipped arms. A volatile expression, conversion or
  // out-of-domain number can change both return type and error behavior.
  const auto &args = call.operands;
  const auto isNull = [&](std::size_t i) { return q.expressions.at(args[i]).kind == ExprKind::Null; };
  const auto key = exactSignedIntegerLiteral(q, args.front());
  bool matched = false, resultNull = args.size() % 2 || isNull(args.size() - 1);
  for (std::size_t i = 0; i < args.size(); ++i) {
    const auto number = exactSignedIntegerLiteral(q, args[i]);
    if (!isNull(i) && (!number || *number < -2147483647 || *number > 2147483647)) return {};
    if (i % 2 && i + 1 < args.size()) {
      // DM compatibility settings are not part of the dialect profile.
      // Do not assume that a NULL key can match a NULL search in DM.
      if (dameng && (!key || !number)) return {};
      if (!matched && key == number) {
        matched = true;
        resultNull = isNull(i + 1);
      }
    }
  }
  return LiteralDecode{resultNull, !isNull(2)};
}

// NVL can evaluate a fallback which COALESCE would skip. Restrict these
// rewrites to side-effect-free literals, without strings, implicit conversions,
// calls, casts, untyped result pairs or mode-dependent empty-string semantics.
std::optional<ExprId> literalNullChoice(DialectProfile profile, const ModelStatement &q,
                                        const ModelExpression &call) {
  const bool dameng = profile.extension == SqlExtension::Dameng;
  const bool tsql = profile.dialect == Dialect::SQLServer && profile.extension == SqlExtension::None;
  const bool mysql = profile.dialect == Dialect::MySQL && profile.extension == SqlExtension::None;
  if (!mysql && !tsql && (profile.dialect != Dialect::Oracle || !(dameng || profile.extension == SqlExtension::None))) return {};
  if (call.kind != ExprKind::Call || call.name.size() != 1 || call.routineResolved ||
      (!call.nameQuoted.empty() && call.nameQuoted.front()) || call.extraOrEmpty().window || call.distinct ||
      call.oracleOrEmpty().macroExpansion || call.oracleOrEmpty().collectionSubscript) return {};
  const auto name = asciiUpper(call.name.front());
  if (mysql) return mysqlLiteralChoice(q, call, name);
  const bool choose = !tsql && !dameng && name == "NVL2";
  if (tsql) {
    if (name != "ISNULL") return {};
  } else if (!choose && name != "NVL" && !(dameng && (name == "ISNULL" || name == "IFNULL"))) return {};
  if (call.operands.size() != (choose ? 3u : 2u)) return {};
  bool typed = false;
  for (std::size_t i = 0; i < call.operands.size(); ++i) {
    const auto id = call.operands[i];
    if (q.expressions.at(id).kind == ExprKind::Null) continue;
    const auto value = exactSignedIntegerLiteral(q, id, false);
    if (!value || *value < -2147483647 || *value > 2147483647) return {};
    if (i || !choose) typed = true;
  }
  // SQL Server supplies INT even for ISNULL(NULL, NULL).
  if (!typed && !tsql) return {};
  const bool firstNull = q.expressions.at(call.operands.front()).kind == ExprKind::Null;
  if (choose) return call.operands[firstNull ? 2 : 1];
  return call.operands[firstNull ? 1 : 0];
}

namespace {
int hexDigit(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  return -1;
}
std::optional<std::pair<std::uint32_t, std::size_t>> unicodeEscape(std::string_view text) {
  if (text.size() < 2 || text.front() != '\\' || (text[1] != 'u' && text[1] != 'U')) return {};
  const std::size_t width = text[1] == 'u' ? 6 : 10;
  if (text.size() < width) return {};
  std::uint32_t point = 0;
  for (std::size_t i = 2; i < width; ++i) {
    const int digit = hexDigit(text[i]);
    if (digit < 0) return {};
    point = (point << 4) | static_cast<std::uint32_t>(digit);
  }
  return std::pair{point, width};
}
DecodedStringEscape utf8Escape(std::uint32_t point, std::size_t width) {
  DecodedStringEscape result;
  result.encodedWidth = width;
  if (point <= 0x7f) {
    result.decodedWidth = 1;
    result.bytes[0] = static_cast<char>(point);
    return result;
  }
  result.decodedWidth = point <= 0x7ff ? 2 : point <= 0xffff ? 3 : 4;
  for (auto i = result.decodedWidth - 1; i > 0; --i) {
    result.bytes[i] = static_cast<char>(0x80 | (point & 0x3f));
    point >>= 6;
  }
  constexpr std::array<unsigned, 5> prefix{0, 0, 0xc0, 0xe0, 0xf0};
  result.bytes[0] = static_cast<char>(prefix[result.decodedWidth] | point);
  return result;
}
} // namespace

std::optional<std::string> decodeSqlUnicodeQuote(std::string_view text, std::string_view escape, Compilation &c) {
  const bool monetDb = c.dialect == Dialect::MonetDb;
  std::string decoded;
  decoded.reserve(text.size());
  const auto point = [](std::string_view digits) -> std::optional<std::uint32_t> {
    std::uint32_t value = 0;
    for (const auto ch : digits) {
      const int digit = hexDigit(ch);
      if (digit < 0) return {};
      value = value * 16 + static_cast<std::uint32_t>(digit);
    }
    return value;
  };
  std::size_t cancellation = 0;
  for (std::size_t position = 0; position < text.size();) {
    if (position >= cancellation) {
      checkStop(c);
      cancellation = position + 4096;
    }
    if (text.substr(position, escape.size()) != escape) {
      decoded += text[position++];
      continue;
    }
    position += escape.size();
    if (text.substr(position, escape.size()) == escape) {
      decoded += escape;
      position += escape.size();
      continue;
    }
    const bool wide = position < text.size() && text[position] == '+';
    if (wide) ++position;
    const auto width = wide ? 6u : 4u;
    if (text.size() - position < width) return {};
    auto value = point(text.substr(position, width));
    position += width;
    if (!value) return {};
    if (!monetDb && *value >= 0xd800 && *value <= 0xdbff && !wide) {
      if (text.substr(position, escape.size()) != escape) return {};
      position += escape.size();
      if (text.size() - position < 4) return {};
      const auto low = point(text.substr(position, 4));
      if (!low || *low < 0xdc00 || *low > 0xdfff) return {};
      *value = 0x10000 + ((*value - 0xd800) << 10) + (*low - 0xdc00);
      position += 4;
    }
    if ((monetDb && *value == 0) || *value > 0x10ffff || (*value >= 0xd800 && *value <= 0xdfff)) return {};
    const auto utf8 = utf8Escape(*value, width);
    decoded.append(utf8.bytes.data(), utf8.decodedWidth);
  }
  return decoded;
}

bool googleSqlHexIntegerPrefix(std::string_view text) {
  return text.size() >= 2 && text.front() == '0' && (text[1] == 'x' || text[1] == 'X');
}

bool googleSqlIntegerToken(std::string_view text) {
  if (!text.empty() && (text.front() == '+' || text.front() == '-')) text.remove_prefix(1);
  return !text.empty() && (googleSqlHexIntegerPrefix(text) || text.find_first_of(".eE") == text.npos);
}

std::optional<std::int64_t> googleSqlInteger(std::string_view text, bool leadingMinus) {
  bool negative = leadingMinus;
  if (!text.empty() && (text.front() == '+' || text.front() == '-')) {
    if (leadingMinus) return {};
    negative = text.front() == '-';
    text.remove_prefix(1);
  }
  const bool hex = googleSqlHexIntegerPrefix(text);
  if (hex) text.remove_prefix(2);
  if (text.empty()) return {};
  std::uint64_t magnitude = 0;
  const auto *end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, magnitude, hex ? 16 : 10);
  constexpr auto max = std::uint64_t{std::numeric_limits<std::int64_t>::max()};
  if (result.ec != std::errc{} || result.ptr != end || magnitude > max + negative) return {};
  if (magnitude > max) return std::numeric_limits<std::int64_t>::min();
  const auto value = static_cast<std::int64_t>(magnitude);
  return negative ? -value : value;
}

bool validFirebirdCharsetName(std::string_view name) {
  return !name.empty() &&
      name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_$") == name.npos;
}

std::optional<std::string> decodeHexOctets(std::string_view digits) {
  if (digits.size() % 2) return {};
  std::string bytes;
  bytes.reserve(digits.size() / 2);
  for (std::size_t i = 0; i < digits.size(); i += 2) {
    const int high = hexDigit(digits[i]), low = hexDigit(digits[i + 1]);
    if (high < 0 || low < 0) return {};
    bytes += static_cast<char>((high << 4) | low);
  }
  return bytes;
}

std::string encodeHexOctets(std::string_view bytes) {
  constexpr std::string_view hex = "0123456789ABCDEF";
  std::string digits;
  digits.reserve(bytes.size() * 2);
  for (const auto ch : bytes) {
    const auto byte = static_cast<unsigned char>(ch);
    digits += hex[byte >> 4];
    digits += hex[byte & 15];
  }
  return digits;
}

std::optional<std::size_t> postgresStringContinuation(std::string_view text, std::size_t at) {
  bool sawNewline = false;
  while (at < text.size()) {
    const auto ch = text[at];
    if (ch == '\n' || ch == '\r') sawNewline = true;
    else if (ch == '-' && at + 1 < text.size() && text[at + 1] == '-') {
      at = text.find_first_of("\r\n", at + 2);
      if (at == text.npos) return {};
      continue;
    } else if (ch != ' ' && ch != '\t' && ch != '\f' && ch != '\v') {
      if (sawNewline && ch == '\'') return at;
      return {};
    }
    ++at;
  }
  return {};
}

std::optional<std::size_t> firebirdStringContinuation(std::string_view text, std::size_t afterQuote) {
  auto at = afterQuote;
  while (at < text.size()) {
    at = text.find_first_not_of(" \t\r\n\f\v", at);
    if (at == text.npos) return {};
    if (text.substr(at, 2) == "--") {
      at = text.find_first_of("\r\n", at + 2);
      if (at == text.npos) return {};
    } else if (text.substr(at, 2) == "/*") {
      const auto end = text.find("*/", at + 2);
      if (end == text.npos) return {};
      at = end + 2;
    } else {
      return at > afterQuote && text[at] == '\'' ? std::optional<std::size_t>{at} : std::nullopt;
    }
  }
  return {};
}

std::optional<DecodedStringEscape> decodePostgresStringEscape(std::string_view text, bool allowZero) {
  if (text.size() < 2 || text.front() != '\\') return {};
  const auto ch = text[1];
  if (ch == 'u' || ch == 'U') {
    const auto first = unicodeEscape(text);
    if (!first) return {};
    auto [point, width] = *first;
    if (point >= 0xd800 && point <= 0xdbff) {
      const auto second = unicodeEscape(text.substr(width));
      if (!second || second->first < 0xdc00 || second->first > 0xdfff) return {};
      point = 0x10000 + ((point - 0xd800) << 10) + (second->first - 0xdc00);
      width += second->second;
    }
    if ((!point && !allowZero) || point > 0x10ffff || (point >= 0xdc00 && point <= 0xdfff)) return {};
    return utf8Escape(point, width);
  }
  std::size_t width = 2;
  auto byte = static_cast<unsigned char>(ch);
  if (ch >= '0' && ch <= '7') {
    byte = static_cast<unsigned char>(ch - '0');
    while (width < 4 && width < text.size() && text[width] >= '0' && text[width] <= '7') {
      byte = static_cast<unsigned char>((byte << 3) | (text[width] - '0'));
      ++width;
    }
  } else if (ch == 'x' && width < text.size() && hexDigit(text[width]) >= 0) {
    byte = static_cast<unsigned char>(hexDigit(text[width++]));
    if (width < text.size() && hexDigit(text[width]) >= 0)
      byte = static_cast<unsigned char>((byte << 4) | hexDigit(text[width++]));
  } else {
    switch (ch) {
    case 'b': byte = '\b'; break;
    case 'f': byte = '\f'; break;
    case 'n': byte = '\n'; break;
    case 'r': byte = '\r'; break;
    case 't': byte = '\t'; break;
    default: break;
    }
  }
  if (!byte && !allowZero) return {};
  return DecodedStringEscape{width, 1, {static_cast<char>(byte)}};
}

std::optional<DecodedStringEscape> decodeCouchbaseSqlEscape(std::string_view text) {
  if (text.size() < 2 || text.front() != '\\') return {};
  auto value = text[1];
  switch (value) {
  case 'u': {
    const auto first = unicodeEscape(text);
    if (!first) return {};
    auto [point, width] = *first;
    if (point >= 0xd800 && point <= 0xdbff) {
      const auto tail = text.substr(width);
      const auto second = tail.size() >= 2 && tail[1] == 'u' ? unicodeEscape(tail) : std::nullopt;
      if (second && second->first >= 0xdc00 && second->first <= 0xdfff) {
        point = 0x10000 + ((point - 0xd800) << 10) + (second->first - 0xdc00);
        width += second->second;
      }
    }
    if (point >= 0xd800 && point <= 0xdfff) point = 0xfffd;
    return utf8Escape(point, width);
  }
  case 'b': value = '\b'; break;
  case 'f': value = '\f'; break;
  case 'n': value = '\n'; break;
  case 'r': value = '\r'; break;
  case 't': value = '\t'; break;
  case '\\': case '"': case '\'': case '/': break;
  default: return {};
  }
  return DecodedStringEscape{2, 1, {value}};
}

static std::optional<DecodedStringEscape> fixedWidthEscape(std::string_view text, bool bytes) {
  if (text.size() < 2 || text.front() != '\\') return {};
  const char marker = text[1];
  if (marker == 'u' || marker == 'U') {
    const auto value = unicodeEscape(text);
    if (bytes || !value || value->first > 0x10ffff ||
        (value->first >= 0xd800 && value->first <= 0xdfff)) return {};
    return utf8Escape(value->first, value->second);
  }
  if (marker == 'x' || marker == 'X') {
    if (text.size() < 4) return {};
    const auto high = hexDigit(text[2]);
    const auto low = hexDigit(text[3]);
    if (high < 0 || low < 0) return {};
    const auto byte = static_cast<std::uint32_t>((high << 4) | low);
    if (!bytes) return utf8Escape(byte, 4);
    return DecodedStringEscape{4, 1, {static_cast<char>(byte)}};
  }
  if (marker >= '0' && marker <= '3') {
    if (text.size() < 4 || text[2] < '0' || text[2] > '7' || text[3] < '0' || text[3] > '7') return {};
    const auto byte = static_cast<std::uint32_t>((marker - '0') * 64 + (text[2] - '0') * 8 + text[3] - '0');
    if (!bytes) return utf8Escape(byte, 4);
    return DecodedStringEscape{4, 1, {static_cast<char>(byte)}};
  }
  char value = marker;
  switch (marker) {
  case 'a': value = '\a'; break;
  case 'b': value = '\b'; break;
  case 'f': value = '\f'; break;
  case 'n': value = '\n'; break;
  case 'r': value = '\r'; break;
  case 't': value = '\t'; break;
  case 'v': value = '\v'; break;
  case '\\': case '\'': case '"': case '`': case '?': break;
  default: return {};
  }
  return DecodedStringEscape{2, 1, {value}};
}

std::optional<DecodedStringEscape> decodeGoogleSqlEscape(std::string_view text, bool bytes) {
  return fixedWidthEscape(text, bytes);
}

std::optional<DecodedStringEscape> decodeCockroachEscape(std::string_view text) {
  if (text.size() < 2 || text.front() != '\\') return {};
  const auto marker = text[1];
  // Both E and b literals decode octal and hex escapes as individual octets.
  // Only the text form requires the assembled sequence to be valid UTF-8.
  if (marker == 'u' || marker == 'U') return fixedWidthEscape(text, false);
  if (marker == 'x' || (marker >= '0' && marker <= '7')) return fixedWidthEscape(text, true);
  if (marker != 'X')
    if (auto decoded = fixedWidthEscape(text, true)) return decoded;
  return DecodedStringEscape{2, 1, {marker}};
}

std::optional<SqlLiteralMap> SqlLiteralMap::create(
    Dialect dialect, const LanguageOptions &options, std::string_view source,
    SourceRange literal, std::size_t decodedSize,
    const std::function<void()> &stop) {
  if (literal.begin >= literal.end || literal.end > source.size()) return {};
  const auto text = source.substr(literal.begin, literal.end - literal.begin);
  const bool mysql = isMySqlDialect(dialect);
  const bool cockroach = dialect == Dialect::PostgreSQL && options.extension == SqlExtension::CockroachDb;
  const bool postgresString = dialect == Dialect::PostgreSQL && (usesCoreSqlGrammar(options.extension) || cockroach);
  const bool firebirdString = dialect == Dialect::Firebird &&
      featureStatus(dialect, options, SqlFeature::FirebirdSegmentedStrings) == FeatureStatus::Available;
  SqlLiteralMap map;
  map.size = decodedSize;
  std::size_t opening = 1, closing = 1;
  const auto initial = text.front();
  if (initial == '\'' || (initial == '"' && mysql && !options.mysqlAnsiIdentifiers())) {
    map.quote = initial;
    map.backslash = mysql && !options.mysqlNoBackslashEscapes;
  } else if (dialect == Dialect::PostgreSQL && initial == '$') {
    auto tagEnd = text.find('$', 1);
    if (tagEnd == std::string_view::npos) return {};
    opening = closing = tagEnd + 1;
    map.delimiter = text.substr(0, opening);
    if (text.size() < opening + closing || text.substr(text.size() - closing) != map.delimiter)
      return {};
  } else if (const auto delimiter = (dialect == Dialect::Oracle || dialect == Dialect::Firebird)
                 ? quesail::sql::detail::alternativeQuoteOffset(text, dialect == Dialect::Oracle) : 0) {
    const auto quote = quesail::sql::detail::alternativeQuote(text, delimiter);
    opening = quote.payloadOffset;
    closing = quote.terminator.size();
    if (text.size() < opening + closing || text.substr(text.size() - closing) != quote.terminator)
      return {};
    map.delimiter = text.substr(text.size() - closing);
  } else if ((dialect == Dialect::PostgreSQL && (initial == 'E' || initial == 'e')) ||
             ((dialect == Dialect::SQLServer || dialect == Dialect::Oracle) && (initial == 'N' || initial == 'n'))) {
    opening = 2;
    if (text.size() < opening + closing || text[1] != '\'') return {};
    map.quote = '\'';
    map.backslash = dialect == Dialect::PostgreSQL;
  } else {
    return {};
  }
  if (text.size() < opening + closing || (map.quote && text.back() != map.quote))
    return {};
  map.payload = {literal.begin + opening, literal.end - closing};
  if (!map.quote)
    return map.payload.end - map.payload.begin == decodedSize ? std::optional{std::move(map)}
                                                              : std::nullopt;
  std::size_t decoded = 0, checkAt = map.payload.begin;
  for (auto pos = map.payload.begin; pos < map.payload.end;) {
    if (stop && pos >= checkAt) {
      stop();
      checkAt = pos + 1024;
    }
    const auto ch = source[pos];
    if (postgresString && ch == '\\' && map.backslash) {
      const auto tail = source.substr(pos, map.payload.end - pos);
      const auto escape = cockroach ? decodeCockroachEscape(tail) : decodePostgresStringEscape(tail);
      if (!escape) return {};
      map.escapes.push_back({pos, decoded, escape->encodedWidth, escape->decodedWidth});
      pos += escape->encodedWidth;
      decoded += escape->decodedWidth;
    } else if ((map.backslash && ch == '\\') || ch == map.quote) {
      if (pos + 1 >= map.payload.end) return {};
      const auto escaped = source[pos + 1];
      if (ch == map.quote && escaped != ch) {
        if (!postgresString && !firebirdString) return {};
        const auto text = source.substr(0, map.payload.end);
        const auto next = postgresString ? postgresStringContinuation(text, pos + 1)
                                         : firebirdStringContinuation(text, pos + 1);
        if (!next) return {};
        map.escapes.push_back({pos, decoded, *next - pos + 1, 0});
        pos = *next + 1;
        continue;
      }
      // MySQL preserves the backslash for escaped LIKE wildcards.
      const std::size_t width = mysql && ch == '\\' &&
          (escaped == '%' || escaped == '_') ? 2 : 1;
      map.escapes.push_back({pos, decoded, 2, width});
      pos += 2;
      decoded += width;
    } else {
      ++pos;
      ++decoded;
    }
  }
  if (decoded != decodedSize) return {};
  return map;
}

std::optional<std::size_t> SqlLiteralMap::decodedOffset(std::size_t offset) const {
  if (offset < payload.begin || offset > payload.end) return {};
  auto entry = std::upper_bound(escapes.begin(), escapes.end(), offset,
      [](std::size_t position, const Escape &escape) { return position < escape.source; });
  if (entry == escapes.begin()) return offset - payload.begin;
  --entry;
  const auto delta = offset - entry->source;
  if (!delta) return entry->decoded;
  if (delta < entry->encodedWidth) return {};
  return entry->decoded + entry->decodedWidth + delta - entry->encodedWidth;
}

std::optional<std::size_t> SqlLiteralMap::sourceOffset(std::size_t offset, bool afterGap) const {
  if (offset > size) return {};
  auto entry = std::upper_bound(escapes.begin(), escapes.end(), offset,
      [](std::size_t position, const Escape &escape) { return position < escape.decoded; });
  if (entry == escapes.begin()) return payload.begin + offset;
  --entry;
  const auto delta = offset - entry->decoded;
  if (!delta) {
    if (afterGap) return entry->source + (entry->decodedWidth ? 0 : entry->encodedWidth);
    return std::lower_bound(escapes.begin(), entry, offset,
        [](const Escape &escape, std::size_t position) { return escape.decoded < position; })->source;
  }
  if (delta < entry->decodedWidth) return {};
  return entry->source + entry->encodedWidth + delta - entry->decodedWidth;
}

std::optional<SourceRange> SqlLiteralMap::sourceRange(SourceRange range) const {
  if (range.begin > range.end) return {};
  // Completion edits that straddle a continuation would erase intervening SQL
  // comments or quote delimiters. Keep edits inside one source segment.
  const auto inside = std::upper_bound(escapes.begin(), escapes.end(), range.begin,
      [](std::size_t position, const Escape &escape) { return position < escape.decoded; });
  for (auto e = inside; e != escapes.end() && e->decoded < range.end; ++e)
    if (!e->decodedWidth) return {};
  const auto begin = sourceOffset(range.begin, true);
  const auto end = range.begin == range.end ? begin : sourceOffset(range.end, false);
  if (!begin || !end) return {};
  return SourceRange{*begin, *end};
}

void SqlLiteralMap::appendEncoded(std::string &out, std::string_view text) const {
  if (!quote) {
    out += text;
    return;
  }
  for (const auto ch : text) {
    if (ch == quote || (backslash && ch == '\\')) out += ch;
    out += ch;
  }
}

bool isCheckedSqlLiteralHead(const Token &token) {
  if (token.kind != TokenKind::Word) return false;
  const auto word = asciiUpper(token.value);
  return word == "SELECT" || word == "TABLE" || word == "VALUES" || word == "WITH" ||
         word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE" ||
         word == "REPLACE";
}

void checkSqlLiteral(Dialect dialect, const LanguageOptions &options, std::string_view source,
                     const ModelExpression &expression, std::vector<Diagnostic> &warnings,
                     bool singleStatement) {
  if (!options.checkEmbeddedSql || expression.kind != ExprKind::String ||
      warnings.size() >= options.limits.diagnostics || expression.value.empty())
    return;
  auto language = options;
  language.checkEmbeddedSql = false;
  language.limits.diagnostics = std::min<std::size_t>(language.limits.diagnostics, 8);
  auto parsed = compile(dialect, expression.value, language);
  const auto first = std::find_if(parsed->tokens.begin(), parsed->tokens.end(),
                                 [](const auto &token) { return token.kind != TokenKind::Comment; });
  if (first == parsed->tokens.end() || !isCheckedSqlLiteralHead(*first)) return;
  const auto map = SqlLiteralMap::create(dialect, options, source, expression.origin,
                                        expression.value.size());
  if (!map) return;
  const auto add = [&](SourceRange decoded, std::string message) {
    if (warnings.size() >= options.limits.diagnostics) return;
    if (const auto range = map->sourceRange(decoded))
      warnings.push_back({DiagnosticCode::DynamicSqlRuntime, *range, std::move(message)});
  };
  for (const auto &diagnostic : parsed->diagnostics) {
    if (diagnostic.code == DiagnosticCode::ExpectedToken ||
        diagnostic.code == DiagnosticCode::LexicalError ||
        diagnostic.code == DiagnosticCode::InvalidEncoding)
      add(diagnostic.range, diagnostic.message);
  }
  if (singleStatement && parsed->ok() && parsed->statements.size() > 1)
    add(parsed->statements[1].range, "PREPARE accepts one SQL statement");
}

void checkStatementSqlLiterals(const Compilation &outer, std::vector<Diagnostic> &warnings,
                               const CatalogSnapshot *catalog) {
  if (!outer.options.checkEmbeddedSql) return;
  const auto check = [&](const ModelStatement &statement, ExprId id, bool single) {
    if (id)
      checkSqlLiteral(outer.dialect, outer.options, outer.source.text(),
                      statement.expressions.at(id), warnings, single);
  };
  auto remainingBytes = std::min<std::size_t>(outer.options.limits.sourceBytes, 192 * 1024);
  for (const auto id : outer.model.roots) {
    const auto &root = outer.model.at(id - 1);
    if (root.prepared && root.prepared->action == PreparedAction::Prepare)
      check(root, root.prepared->source, true);
    if (root.tiDbIndexAdvisor)
      check(root, root.tiDbIndexAdvisor->queryText, false);
    if (const auto &execute = root.sqlServerExecute) {
      const auto batch = execute->embeddedBatch ? execute->embeddedBatch
          : analyzeSqlServerDynamicBatch(outer, root, catalog, remainingBytes);
      if (batch)
        for (const auto &advisory : batch->advisories) {
          if (warnings.size() >= outer.options.limits.diagnostics) break;
          warnings.push_back(advisory);
        }
    }
  }
}

} // namespace quesail::sql::compiler
