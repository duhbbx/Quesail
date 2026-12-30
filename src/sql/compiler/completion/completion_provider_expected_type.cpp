#include "quesail/sql/compiler/completion_provider.hpp"
#include "quesail/sql/compiler/completion_dialect_tables.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/function_signatures.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace quesail::sql::compiler {
namespace {

constexpr std::size_t kMaxProceduralScanBytes = 65536;
constexpr std::size_t kMaxProceduralSymbols = 256;
constexpr std::string_view kDetailSep = " \xc2\xb7 "; // " · " UTF-8
constexpr std::string_view kMatchTag = " \xc2\xb7 match";

char upperChar(char c) noexcept {
  return (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c;
}
std::string toUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) out.push_back(upperChar(c));
  return out;
}
bool asciiEqUpper(std::string_view s, std::string_view upper) noexcept {
  if (s.size() != upper.size()) return false;
  for (std::size_t i = 0; i < s.size(); ++i)
    if (upperChar(s[i]) != upper[i]) return false;
  return true;
}
std::string_view trimAscii(std::string_view s) noexcept {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
  return s;
}
bool isWordStartByte(unsigned char c) noexcept {
  return c >= 128 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}
bool isWordBodyByte(unsigned char c) noexcept {
  return isWordStartByte(c) || (c >= '0' && c <= '9') || c == '#';
}
bool isIdentToken(const Token &t) noexcept { return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier; }
bool isSymbolEq(const Token &t, std::string_view sym) noexcept { return t.kind == TokenKind::Symbol && t.value == sym; }
bool isWordEq(const Token &t, std::string_view upper) noexcept { return t.kind == TokenKind::Word && asciiEqUpper(t.value, upper); }
bool isNumericTypeCategory(TypeFamily f) noexcept {
  return f == TypeFamily::Integer || f == TypeFamily::Numeric || f == TypeFamily::Decimal || f == TypeFamily::Floating;
}
bool isStringTypeCategory(TypeFamily f) noexcept {
  return f == TypeFamily::String || f == TypeFamily::Character || f == TypeFamily::VarCharacter;
}
bool isTemporalTypeCategory(TypeFamily f) noexcept {
  return f == TypeFamily::Date || f == TypeFamily::Time || f == TypeFamily::Timestamp || f == TypeFamily::Interval;
}
bool isBinaryTypeCategory(TypeFamily f) noexcept {
  return f == TypeFamily::Bytes || f == TypeFamily::Binary || f == TypeFamily::VarBinary;
}
bool isNumericCategory(ValueType v) noexcept { return v == ValueType::Integer || v == ValueType::Decimal; }

// Shared built-in function classification tables (used for both call return
// inference and candidate ranking).
bool isStringResultFunction(std::string_view fn) noexcept {
  static constexpr std::array<std::string_view, 28> kSet{{
      "BTRIM", "CHAR", "CHR", "CONCAT", "CONCAT_WS", "GROUP_CONCAT", "INITCAP", "LCASE",
      "LEFT", "LISTAGG", "LOWER", "LPAD", "LTRIM", "REGEXP_REPLACE", "REPLACE", "REVERSE",
      "RIGHT", "RPAD", "RTRIM", "SPLIT_PART", "STRING_AGG", "SUBSTR", "SUBSTRING", "TO_CHAR",
      "TRANSLATE", "TRIM", "UCASE", "UPPER"}};
  static_assert(isSortedWords(kSet));
  return containsSortedWord(kSet, fn);
}
bool isIntResultFunction(std::string_view fn) noexcept {
  static constexpr std::array<std::string_view, 22> kSet{{
      "BIT_LENGTH", "CEIL", "CEILING", "CHARACTER_LENGTH", "CHAR_LENGTH", "COUNT", "DATEDIFF", "DAY",
      "FLOOR", "HOUR", "INSTR", "LENGTH", "LOCATE", "MINUTE", "MONTH", "OCTET_LENGTH",
      "POSITION", "SECOND", "SIGN", "STRPOS", "TIMESTAMPDIFF", "YEAR"}};
  static_assert(isSortedWords(kSet));
  return containsSortedWord(kSet, fn);
}
bool isNumericResultFunction(std::string_view fn) noexcept {
  static constexpr std::array<std::string_view, 16> kSet{{
      "ABS", "AVG", "EXP", "EXTRACT", "LN", "LOG", "LOG10", "MOD",
      "MONTHS_BETWEEN", "POW", "POWER", "ROUND", "SQRT", "SUM", "TRUNC", "TRUNCATE",}};
  static_assert(isSortedWords(kSet));
  return containsSortedWord(kSet, fn);
}
bool isTemporalResultFunction(std::string_view fn) noexcept {
  static constexpr std::array<std::string_view, 17> kSet{{
      "ADD_MONTHS", "CURRENT_DATE", "CURRENT_TIME", "CURRENT_TIMESTAMP", "DATEADD", "DATE_ADD", "DATE_SUB", "DATE_TRUNC",
      "GETDATE", "GETUTCDATE", "LOCALTIMESTAMP", "NOW", "STR_TO_DATE", "SYSDATE", "SYSTIMESTAMP", "TO_DATE",
      "TO_TIMESTAMP"}};
  static_assert(isSortedWords(kSet));
  return containsSortedWord(kSet, fn);
}

struct ClassifiedType {
  ValueType valueType = ValueType::Unknown;
  TypeFamily typeFamily = TypeFamily::Unknown;
  bool known() const noexcept { return valueType != ValueType::Unknown || typeFamily != TypeFamily::Unknown; }
};

ClassifiedType classifySqlTypeText(std::string_view raw) {
  raw = trimAscii(raw);
  if (raw.empty()) return {};
  const std::size_t parenPos = raw.find('(');
  std::string_view head = parenPos == std::string_view::npos ? raw : raw.substr(0, parenPos);
  if (const auto dot = head.rfind('.'); dot != std::string_view::npos) head = head.substr(dot + 1);
  if (head.size() >= 2 &&
      ((head.front() == '"' && head.back() == '"') || (head.front() == '`' && head.back() == '`') ||
       (head.front() == '[' && head.back() == ']'))) {
    head.remove_prefix(1);
    head.remove_suffix(1);
  }
  const std::string up = toUpperAscii(trimAscii(head));
  const auto sp = up.find_first_of(" \t\r\n");
  const std::string_view base = sp == std::string::npos ? std::string_view(up) : std::string_view(up).substr(0, sp);

  static constexpr std::array<std::string_view, 21> kIntTypes{{
      "BIGINT", "BIGSERIAL", "BINARY_INTEGER", "INT", "INT2", "INT4", "INT8", "INTEGER",
      "MEDIUMINT", "NATURAL", "NATURALN", "PLS_INTEGER", "POSITIVE", "POSITIVEN", "SERIAL", "SIGNTYPE",
      "SIMPLE_INTEGER", "SMALLINT", "SMALLSERIAL", "TINYINT", "YEAR"}};
  static_assert(isSortedWords(kIntTypes));
  static constexpr std::array<std::string_view, 6> kDecTypes{{
      "DEC", "DECIMAL", "FIXED", "MONEY", "NUMERIC", "SMALLMONEY"}};
  static_assert(isSortedWords(kDecTypes));
  static constexpr std::array<std::string_view, 7> kFloatTypes{{
      "BINARY_DOUBLE", "BINARY_FLOAT", "DOUBLE", "FLOAT", "FLOAT4", "FLOAT8", "REAL"}};
  static_assert(isSortedWords(kFloatTypes));
  static constexpr std::array<std::string_view, 21> kVarCharTypes{{
      "BPCHAR", "CHAR_VARYING", "CITEXT", "CLOB", "ENUM", "JSON", "JSONB", "LONGTEXT",
      "MEDIUMTEXT", "NCLOB", "NVARCHAR", "NVARCHAR2", "STRING", "SYSNAME", "TEXT", "TINYTEXT",
      "UNIQUEIDENTIFIER", "UUID", "VARCHAR", "VARCHAR2", "XML"}};
  static_assert(isSortedWords(kVarCharTypes));
  static constexpr std::array<std::string_view, 8> kBinTypes{{
      "BLOB", "BYTEA", "IMAGE", "LONGBLOB", "MEDIUMBLOB", "RAW", "TINYBLOB", "VARBINARY",}};
  static_assert(isSortedWords(kBinTypes));
  static constexpr std::array<std::string_view, 6> kTsTypes{{
      "DATETIME", "DATETIME2", "DATETIMEOFFSET", "SMALLDATETIME", "TIMESTAMP", "TIMESTAMPTZ"}};
  static_assert(isSortedWords(kTsTypes));

  if (containsSortedWord(kIntTypes, base)) return {ValueType::Integer, TypeFamily::Integer};
  if (base == "NUMBER") {
    if (parenPos != std::string_view::npos) {
      if (const auto closePos = raw.find(')', parenPos + 1); closePos != std::string_view::npos) {
        const auto args = raw.substr(parenPos + 1, closePos - parenPos - 1);
        if (const auto comma = args.find(','); comma != std::string_view::npos) {
          const auto scale = trimAscii(args.substr(comma + 1));
          return (!scale.empty() && scale != "0") ? ClassifiedType{ValueType::Decimal, TypeFamily::Decimal}
                                                  : ClassifiedType{ValueType::Integer, TypeFamily::Integer};
        }
        return {ValueType::Integer, TypeFamily::Integer};
      }
    }
    return {ValueType::Decimal, TypeFamily::Numeric};
  }
  if (containsSortedWord(kDecTypes, base)) return {ValueType::Decimal, TypeFamily::Decimal};
  if (containsSortedWord(kFloatTypes, base)) return {ValueType::Decimal, TypeFamily::Floating};
  if (base == "BOOL" || base == "BOOLEAN" || base == "BIT") return {ValueType::Boolean, TypeFamily::Boolean};
  if (base == "CHAR" || base == "NCHAR" || base == "CHARACTER") {
    return {ValueType::String, up.find("VARYING") != std::string::npos ? TypeFamily::VarCharacter : TypeFamily::Character};
  }
  if (containsSortedWord(kVarCharTypes, base)) return {ValueType::String, TypeFamily::VarCharacter};
  if (base == "BINARY") return {ValueType::Binary, TypeFamily::Binary};
  if (containsSortedWord(kBinTypes, base)) return {ValueType::Binary, TypeFamily::VarBinary};
  if (base == "DATE") return {ValueType::Unknown, TypeFamily::Date};
  if (base == "TIME" || base == "TIMETZ") return {ValueType::Unknown, TypeFamily::Time};
  if (containsSortedWord(kTsTypes, base)) return {ValueType::Unknown, TypeFamily::Timestamp};
  if (base == "INTERVAL") return {ValueType::Unknown, TypeFamily::Interval};
  return {};
}

// Lightweight fallback SQL tokenizer used when CompletionContext has no
// pre-lexed tokens (or to scan the enclosing procedural block beyond cursor).
std::vector<Token> scanSqlTokens(std::string_view src, std::size_t limitOffset) {
  std::vector<Token> out;
  const std::size_t end = std::min(src.size(), limitOffset);
  for (std::size_t i = 0; i < end;) {
    const unsigned char ch = static_cast<unsigned char>(src[i]);
    if (std::isspace(ch)) { ++i; continue; }
    if (ch == '-' && i + 1 < end && src[i + 1] == '-') {
      for (i += 2; i < end && src[i] != '\n'; ++i) {}
      continue;
    }
    if (ch == '/' && i + 1 < end && src[i + 1] == '*') {
      for (i += 2; i + 1 < end && !(src[i] == '*' && src[i + 1] == '/'); ++i) {}
      i = (i + 1 < end) ? i + 2 : end;
      continue;
    }
    if (ch == '$') {
      std::size_t j = i + 1;
      while (j < end && (std::isalnum(static_cast<unsigned char>(src[j])) || src[j] == '_')) ++j;
      if (j < end && src[j] == '$') {
        out.push_back(Token{TokenKind::Symbol, {i, j + 1}, std::string(src.substr(i, j + 1 - i))});
        i = j + 1; continue;
      }
      if (j > i + 1) {
        out.push_back(Token{TokenKind::Parameter, {i, j}, std::string(src.substr(i, j - i))});
        i = j; continue;
      }
    }
    if (ch == '\'') {
      const std::size_t start = i++;
      while (i < end) {
        if (src[i] == '\'' && i + 1 < end && src[i + 1] == '\'') { i += 2; continue; }
        if (src[i++] == '\'') break;
      }
      out.push_back(Token{TokenKind::String, {start, i}, std::string(src.substr(start, i - start))});
      continue;
    }
    if (ch == '"' || ch == '`' || ch == '[') {
      const char close = ch == '[' ? ']' : static_cast<char>(ch);
      const std::size_t start = i++;
      std::string val;
      while (i < end) {
        if (src[i] == close && i + 1 < end && src[i + 1] == close) { val.push_back(close); i += 2; continue; }
        if (src[i] == close) { ++i; break; }
        val.push_back(src[i++]);
      }
      out.push_back(Token{TokenKind::Identifier, {start, i}, std::move(val)});
      continue;
    }
    if (ch == '@') {
      const std::size_t start = i++;
      if (i < end && src[i] == '@') ++i;
      while (i < end && isWordBodyByte(static_cast<unsigned char>(src[i]))) ++i;
      out.push_back(Token{i > start + 1 ? TokenKind::Parameter : TokenKind::Symbol,
                          {start, i}, std::string(src.substr(start, i - start))});
      continue;
    }
    if (ch == ':') {
      if (i + 1 < end && (src[i + 1] == '=' || src[i + 1] == ':')) {
        out.push_back(Token{TokenKind::Symbol, {i, i + 2}, std::string(src.substr(i, 2))});
        i += 2; continue;
      }
      if (i + 1 < end && isWordStartByte(static_cast<unsigned char>(src[i + 1]))) {
        const std::size_t start = i++;
        while (i < end && isWordBodyByte(static_cast<unsigned char>(src[i]))) ++i;
        out.push_back(Token{TokenKind::Parameter, {start, i}, std::string(src.substr(start, i - start))});
        continue;
      }
      out.push_back(Token{TokenKind::Symbol, {i, i + 1}, ":"});
      ++i; continue;
    }
    if (std::isdigit(ch)) {
      const std::size_t start = i++;
      while (i < end && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
      if (i + 1 < end && src[i] == '.' && std::isdigit(static_cast<unsigned char>(src[i + 1]))) {
        for (++i; i < end && std::isdigit(static_cast<unsigned char>(src[i])); ++i) {}
      }
      out.push_back(Token{TokenKind::Number, {start, i}, std::string(src.substr(start, i - start))});
      continue;
    }
    if (isWordStartByte(ch)) {
      const std::size_t start = i++;
      while (i < end && isWordBodyByte(static_cast<unsigned char>(src[i]))) ++i;
      out.push_back(Token{TokenKind::Word, {start, i}, std::string(src.substr(start, i - start))});
      continue;
    }
    if (i + 2 < end && (src.substr(i, 3) == "<=>" || src.substr(i, 3) == "->>")) {
      out.push_back(Token{TokenKind::Symbol, {i, i + 3}, std::string(src.substr(i, 3))});
      i += 3; continue;
    }
    if (i + 1 < end) {
      const std::string_view two = src.substr(i, 2);
      if (two == "<=" || two == ">=" || two == "<>" || two == "!=" ||
          two == "||" || two == "->" || two == "=>" || two == "..") {
        out.push_back(Token{TokenKind::Symbol, {i, i + 2}, std::string(two)});
        i += 2; continue;
      }
    }
    out.push_back(Token{TokenKind::Symbol, {i, i + 1}, std::string(1, src[i])});
    ++i;
  }
  return out;
}

std::optional<std::size_t> prevNonComment(const std::vector<Token> &toks, std::size_t end) noexcept {
  while (end > 0) {
    if (toks[--end].kind != TokenKind::Comment) return end;
  }
  return std::nullopt;
}
std::optional<std::size_t> findMatchingOpenParen(const std::vector<Token> &toks, std::size_t closeIdx) noexcept {
  std::size_t depth = 0;
  for (std::size_t i = closeIdx; i > 0;) {
    --i;
    if (toks[i].kind == TokenKind::Comment) continue;
    if (isSymbolEq(toks[i], ")")) ++depth;
    else if (isSymbolEq(toks[i], "(")) {
      if (depth == 0) return i;
      --depth;
    }
  }
  return std::nullopt;
}
bool isComparisonOpSym(std::string_view v) noexcept {
  return v == "=" || v == "<>" || v == "!=" || v == "<" || v == "<=" ||
         v == ">" || v == ">=" || v == "<=>";
}
bool isDollarTag(const Token &t) noexcept {
  return t.kind == TokenKind::Symbol && t.value.size() >= 2 &&
         t.value.front() == '$' && t.value.back() == '$';
}
bool isReservedNonDeclWord(std::string_view upper) noexcept {
  static constexpr std::array<std::string_view, 71> kNonDecl{{
      "ALTER", "AS", "ASSERT", "BEGIN", "CALL", "CATCH", "CLOSE", "COMMIT",
      "CONDITION", "CONSTANT", "CONTINUE", "CREATE", "CURSOR", "DEALLOCATE", "DECLARE", "DEFAULT",
      "DELETE", "DIAGNOSTICS", "DO", "DROP", "ELSE", "ELSEIF", "ELSIF", "END",
      "EXCEPTION", "EXEC", "EXECUTE", "EXIT", "FETCH", "FOR", "FOREACH", "FUNCTION",
      "GOTO", "GRANT", "HANDLER", "IF", "INSERT", "IS", "ITERATE", "LEAVE",
      "LOOP", "MERGE", "NOT", "NULL", "OPEN", "PACKAGE", "PRAGMA", "PRINT",
      "PROC", "PROCEDURE", "RAISE", "REPEAT", "RESIGNAL", "RETURN", "REVOKE", "ROLLBACK",
      "SAVEPOINT", "SELECT", "SET", "SIGNAL", "SUBTYPE", "THEN", "TRIGGER", "TRY",
      "TYPE", "UNTIL", "UPDATE", "USE", "WHEN", "WHILE", "WITH"}};
  static_assert(isSortedWords(kNonDecl));
  return containsSortedWord(kNonDecl, upper) != 0;
}
bool isParamModeWord(std::string_view u) noexcept {
  return u == "IN" || u == "OUT" || u == "INOUT" || u == "NOCOPY" || u == "VARIADIC";
}
std::string stripLeadingColon(std::string_view name) {
  if (!name.empty() && name.front() == ':') name.remove_prefix(1);
  return std::string(name);
}

bool looksLikeRoutineSource(const std::vector<Token> &toks, const CompletionContext &ctx) noexcept {
  if (ctx.insideRoutine || (ctx.cstContext && ctx.cstContext->insideRoutine)) return true;
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokenKind::Word) continue;
    const std::string u = toUpperAscii(toks[i].value);
    if (u == "CREATE" || u == "ALTER") {
      std::size_t j = i + 1;
      if (j + 1 < toks.size() && isWordEq(toks[j], "OR") &&
          (isWordEq(toks[j + 1], "REPLACE") || isWordEq(toks[j + 1], "ALTER"))) j += 2;
      while (j < toks.size() &&
             (isWordEq(toks[j], "EDITIONABLE") || isWordEq(toks[j], "NONEDITIONABLE") ||
              isWordEq(toks[j], "TEMP") || isWordEq(toks[j], "TEMPORARY"))) ++j;
      if (j < toks.size() && isWordEq(toks[j], "DEFINER")) {
        while (j < toks.size() && j - i <= 14 && !isSymbolEq(toks[j], ";")) {
          if (isWordEq(toks[j], "FUNCTION") || isWordEq(toks[j], "PROCEDURE") || isWordEq(toks[j], "TRIGGER"))
            return true;
          ++j;
        }
      }
      if (j < toks.size() &&
          (isWordEq(toks[j], "FUNCTION") || isWordEq(toks[j], "PROCEDURE") ||
           isWordEq(toks[j], "PROC") || isWordEq(toks[j], "TRIGGER") || isWordEq(toks[j], "PACKAGE")))
        return true;
    } else if (u == "DECLARE" && i + 1 < toks.size()) {
      if (toks[i + 1].kind == TokenKind::Parameter || isIdentToken(toks[i + 1])) return true;
    } else if (u == "DO" && i + 1 < toks.size() && (isDollarTag(toks[i + 1]) || isWordEq(toks[i + 1], "BEGIN"))) {
      return true;
    } else if (u == "BEGIN" && i + 1 < toks.size() &&
               (isWordEq(toks[i + 1], "DECLARE") || isWordEq(toks[i + 1], "SET") ||
                isWordEq(toks[i + 1], "IF") || isWordEq(toks[i + 1], "FOR") ||
                isWordEq(toks[i + 1], "WHILE") || isWordEq(toks[i + 1], "LOOP") ||
                isWordEq(toks[i + 1], "SELECT") || isWordEq(toks[i + 1], "RETURN") || isWordEq(toks[i + 1], "OPEN"))) {
      return true;
    } else if (u == "CURSOR" && i + 2 < toks.size() && isIdentToken(toks[i + 1])) {
      return true;
    }
  }
  return false;
}

ClassifiedType resolveAnchoredType(const std::vector<std::string> &path,
                                   bool isRowType,
                                   const CompletionContext &ctx) {
  if (isRowType || !ctx.catalog || path.size() < 2) return {};
  const NameResolutionContext lookup = ctx.names ? *ctx.names : NameResolutionContext{};
  const auto table = ctx.catalog->findTable(lookup, std::vector<std::string>(path.begin(), path.end() - 1));
  if (!table) return {};
  const std::string targetUpper = toUpperAscii(path.back());
  for (const auto &col : table->columns) {
    if (toUpperAscii(col.name) == targetUpper)
      return {col.type, col.sqlType ? col.sqlType->family : TypeFamily::Unknown};
  }
  return {};
}

struct ParsedType {
  std::string text;
  ClassifiedType classified;
  std::size_t nextIndex = 0;
};

ParsedType parseTypeSpec(const std::vector<Token> &toks,
                         std::size_t startIdx,
                         const CompletionContext &ctx,
                         bool stopAtCloseParen) {
  ParsedType res;
  std::size_t i = startIdx;
  if (i >= toks.size()) { res.nextIndex = i; return res; }
  std::vector<std::string> path;
  std::size_t j = i;
  while (j < toks.size() && isIdentToken(toks[j])) {
    path.push_back(toks[j++].value);
    if (j < toks.size() && isSymbolEq(toks[j], ".")) { ++j; continue; }
    break;
  }
  if (!path.empty() && j + 1 < toks.size() && isSymbolEq(toks[j], "%") &&
      (isWordEq(toks[j + 1], "TYPE") || isWordEq(toks[j + 1], "ROWTYPE"))) {
    const bool isRow = isWordEq(toks[j + 1], "ROWTYPE");
    for (std::size_t k = 0; k < path.size(); ++k) {
      if (k > 0) res.text.push_back('.');
      res.text += path[k];
    }
    res.text += isRow ? "%ROWTYPE" : "%TYPE";
    res.classified = resolveAnchoredType(path, isRow, ctx);
    res.nextIndex = j + 2;
    return res;
  }

  int parenDepth = 0;
  std::string text;
  while (i < toks.size()) {
    const auto &tok = toks[i];
    if (parenDepth == 0) {
      if (isSymbolEq(tok, ";") || isSymbolEq(tok, ":=") || isSymbolEq(tok, "=") || isSymbolEq(tok, ",")) break;
      if (stopAtCloseParen && isSymbolEq(tok, ")")) break;
      if (tok.kind == TokenKind::Word) {
        const std::string u = toUpperAscii(tok.value);
        if (u == "DEFAULT" || u == "NOT" || u == "NULL" || u == "OUTPUT" || u == "READONLY" ||
            u == "IN" || u == "OUT" || u == "INOUT" || u == "AS" || u == "IS" || u == "BEGIN" ||
            u == "RETURN" || u == "RETURNS" || u == "COLLATE" || (u == "CHARACTER" && !text.empty())) break;
        if (u == "PRECISION" || u == "VARYING" || u == "WITH" || u == "WITHOUT" || u == "TIME" ||
            u == "ZONE" || u == "LOCAL" || u == "UNSIGNED" || u == "SIGNED" || u == "ZEROFILL" ||
            u == "BYTE" || u == "CHAR") {
          if (!text.empty()) text.push_back(' ');
          text += tok.value;
          ++i;
          continue;
        }
        if (!text.empty()) break;
      }
    }
    if (isSymbolEq(tok, "(")) { ++parenDepth; text.push_back('('); ++i; continue; }
    if (isSymbolEq(tok, ")")) {
      if (parenDepth == 0) break;
      --parenDepth; text.push_back(')'); ++i; continue;
    }
    if (isSymbolEq(tok, ",") || isSymbolEq(tok, ".")) { text += tok.value; ++i; continue; }
    if (!text.empty() && text.back() != '(' && text.back() != '.' && text.back() != ',') text.push_back(' ');
    text += tok.value;
    ++i;
    if (parenDepth == 0 && tok.kind == TokenKind::Word) {
      if (i < toks.size() && isSymbolEq(toks[i], "(")) continue;
      if (i < toks.size() && toks[i].kind == TokenKind::Word) {
        const std::string nu = toUpperAscii(toks[i].value);
        if (nu == "PRECISION" || nu == "VARYING" || nu == "WITH" || nu == "WITHOUT" ||
            nu == "UNSIGNED" || nu == "SIGNED") continue;
      }
      if (i < toks.size() && isSymbolEq(toks[i], "[")) {
        text += "[]";
        while (i < toks.size() && !isSymbolEq(toks[i], "]")) ++i;
        if (i < toks.size()) ++i;
      }
      break;
    }
  }
  res.classified = classifySqlTypeText(text);
  res.text = std::move(text);
  res.nextIndex = i;
  return res;
}

void upsertSymbol(std::vector<ProceduralLocalSymbol> &out,
                  std::unordered_map<std::string, std::size_t> &index,
                  ProceduralLocalSymbol sym) {
  if (sym.name.empty()) return;
  const std::string key = toUpperAscii(sym.name);
  if (auto it = index.find(key); it != index.end()) {
    auto &ex = out[it->second];
    const bool exTyped = ex.valueType != ValueType::Unknown || ex.typeFamily != TypeFamily::Unknown || !ex.sqlTypeName.empty();
    const bool newTyped = sym.valueType != ValueType::Unknown || sym.typeFamily != TypeFamily::Unknown || !sym.sqlTypeName.empty();
    if (sym.isParameter || sym.isCursor || (newTyped && !exTyped)) ex = std::move(sym);
    return;
  }
  if (out.size() >= kMaxProceduralSymbols) return;
  index.emplace(key, out.size());
  out.push_back(std::move(sym));
}

void parseParamList(const std::vector<Token> &toks,
                    std::size_t openParen,
                    std::size_t closeParen,
                    const CompletionContext &ctx,
                    std::vector<ProceduralLocalSymbol> &out,
                    std::unordered_map<std::string, std::size_t> &index) {
  for (std::size_t i = openParen + 1; i < closeParen;) {
    std::size_t itemEnd = i;
    int depth = 0;
    while (itemEnd < closeParen) {
      if (isSymbolEq(toks[itemEnd], "(")) ++depth;
      else if (isSymbolEq(toks[itemEnd], ")") && depth > 0) --depth;
      else if (depth == 0 && isSymbolEq(toks[itemEnd], ",")) break;
      ++itemEnd;
    }
    if (itemEnd > i) {
      bool isOut = false;
      std::size_t cur = i;
      while (cur < itemEnd && toks[cur].kind == TokenKind::Word && isParamModeWord(toUpperAscii(toks[cur].value))) {
        const std::string mu = toUpperAscii(toks[cur++].value);
        if (mu == "OUT" || mu == "INOUT") isOut = true;
      }
      if (cur < itemEnd && (isIdentToken(toks[cur]) || toks[cur].kind == TokenKind::Parameter)) {
        std::string paramName = toks[cur++].value;
        while (cur < itemEnd && toks[cur].kind == TokenKind::Word && isParamModeWord(toUpperAscii(toks[cur].value))) {
          const std::string mu = toUpperAscii(toks[cur++].value);
          if (mu == "OUT" || mu == "INOUT") isOut = true;
        }
        for (std::size_t k = cur; k < itemEnd; ++k)
          if (isWordEq(toks[k], "OUTPUT") || isWordEq(toks[k], "OUT")) { isOut = true; break; }
        if (!isReservedNonDeclWord(toUpperAscii(paramName))) {
          const ParsedType pt = parseTypeSpec(toks, cur, ctx, true);
          upsertSymbol(out, index, {std::move(paramName), pt.text, pt.classified.valueType,
                                    pt.classified.typeFamily, CompletionKind::RoutineParameter, true, isOut, false, false});
        }
      }
    }
    i = itemEnd + 1;
  }
}

void parseTsqlUnparenParams(const std::vector<Token> &toks,
                            std::size_t startIdx,
                            const CompletionContext &ctx,
                            std::vector<ProceduralLocalSymbol> &out,
                            std::unordered_map<std::string, std::size_t> &index) {
  for (std::size_t i = startIdx;
       i < toks.size() && !isWordEq(toks[i], "AS") && !isWordEq(toks[i], "BEGIN") && !isSymbolEq(toks[i], ";");) {
    if (toks[i].kind == TokenKind::Parameter && !toks[i].value.empty() && toks[i].value.front() == '@') {
      const std::string name = toks[i].value;
      const ParsedType pt = parseTypeSpec(toks, i + 1, ctx, true);
      bool isOut = false;
      std::size_t j = pt.nextIndex;
      while (j < toks.size() && !isSymbolEq(toks[j], ",") && !isWordEq(toks[j], "AS") &&
             !isWordEq(toks[j], "BEGIN") && !isSymbolEq(toks[j], ";")) {
        if (isWordEq(toks[j], "OUT") || isWordEq(toks[j], "OUTPUT")) isOut = true;
        ++j;
      }
      upsertSymbol(out, index, {name, pt.text, pt.classified.valueType, pt.classified.typeFamily,
                                CompletionKind::RoutineParameter, true, isOut, false, false});
      i = (j < toks.size() && isSymbolEq(toks[j], ",")) ? j + 1 : j;
      continue;
    }
    ++i;
  }
}

ClassifiedType lookupRelationColumnType(const CompletionContext &ctx, const std::vector<std::string> &parts) {
  if (parts.empty()) return {};
  const std::string colUpper = toUpperAscii(parts.back());
  const bool qualified = parts.size() >= 2;
  const std::string qualUpper = qualified ? toUpperAscii(parts[parts.size() - 2]) : std::string{};
  auto searchDef = [&](const TableDefinition *def) -> std::optional<ClassifiedType> {
    if (!def) return std::nullopt;
    for (const auto &col : def->columns) {
      if (toUpperAscii(col.name) == colUpper) {
        ClassifiedType ct{col.type, col.sqlType ? col.sqlType->family : TypeFamily::Unknown};
        return ct.known() ? std::optional<ClassifiedType>(ct) : std::nullopt;
      }
    }
    return std::nullopt;
  };
  auto checkRels = [&](const auto &rels) -> std::optional<ClassifiedType> {
    std::optional<ClassifiedType> found;
    for (const auto &rel : rels) {
      if (qualified &&
          !(!rel.alias.empty() && toUpperAscii(rel.alias) == qualUpper) &&
          !(!rel.tableName.empty() && toUpperAscii(rel.tableName.back()) == qualUpper)) continue;
      auto def = rel.definition;
      if (!def && ctx.catalog && !rel.tableName.empty()) {
        const NameResolutionContext lookup = ctx.names ? *ctx.names : NameResolutionContext{};
        if (auto tbl = ctx.catalog->findTable(lookup, rel.tableName))
          def = std::make_shared<const TableDefinition>(std::move(*tbl));
      }
      const auto ct = searchDef(def.get());
      if (!ct) continue;
      if (qualified) return ct;
      if (!found) found = ct;
      else if (found->valueType != ct->valueType || found->typeFamily != ct->typeFamily) return std::nullopt;
    }
    return found;
  };
  if (ctx.visibleRelations) if (auto ct = checkRels(*ctx.visibleRelations)) return *ct;
  if (ctx.cstContext) if (auto ct = checkRels(ctx.cstContext->visibleRelations)) return *ct;
  return {};
}

ClassifiedType inferExprTypeAtEnd(const std::vector<Token> &toks,
                                  std::size_t endIdx,
                                  const CompletionContext &ctx,
                                  const std::vector<ProceduralLocalSymbol> *localSyms);

ClassifiedType lookupVariableOrColumnType(const std::vector<std::string> &parts,
                                          const CompletionContext &ctx,
                                          const std::vector<ProceduralLocalSymbol> *localSyms) {
  if (parts.empty()) return {};
  if (parts.size() == 1) {
    const std::string target = toUpperAscii(parts.front());
    const std::string noAt = (!target.empty() && target.front() == '@') ? target.substr(1) : target;
    if (ctx.cstContext) {
      for (const auto &sym : ctx.cstContext->visibleSymbols) {
        if (sym.kind != ScopeSymbolKind::Parameter && sym.kind != ScopeSymbolKind::LocalVariable) continue;
        const std::string su = toUpperAscii(sym.name);
        if (su == target || su == noAt) {
          ClassifiedType ct{sym.valueType, sym.typeFamily};
          if (ct.known()) return ct;
        }
      }
    }
    if (localSyms) {
      for (const auto &sym : *localSyms) {
        const std::string su = toUpperAscii(sym.name);
        if (su == target || su == noAt) {
          ClassifiedType ct{sym.valueType, sym.typeFamily};
          if (ct.known()) return ct;
        }
      }
    }
  }
  return lookupRelationColumnType(ctx, parts);
}

ClassifiedType inferFunctionReturnType(std::string_view fnUpper,
                                       const std::vector<Token> &toks,
                                       std::size_t openParen,
                                       std::size_t closeParen,
                                       const CompletionContext &ctx,
                                       const std::vector<ProceduralLocalSymbol> *localSyms) {
  if (isStringResultFunction(fnUpper)) return {ValueType::String, TypeFamily::VarCharacter};
  if (isIntResultFunction(fnUpper)) return {ValueType::Integer, TypeFamily::Integer};
  if (isNumericResultFunction(fnUpper)) return {ValueType::Decimal, TypeFamily::Numeric};
  if (isTemporalResultFunction(fnUpper)) {
    if (fnUpper == "CURRENT_DATE" || fnUpper == "TO_DATE") return {ValueType::Unknown, TypeFamily::Date};
    if (fnUpper == "CURRENT_TIME") return {ValueType::Unknown, TypeFamily::Time};
    return {ValueType::Unknown, TypeFamily::Timestamp};
  }
  if (fnUpper == "CAST" || fnUpper == "TRY_CAST") {
    int depth = 0;
    for (std::size_t k = openParen + 1; k < closeParen; ++k) {
      if (toks[k].kind == TokenKind::Comment) continue;
      if (isSymbolEq(toks[k], "(")) { ++depth; continue; }
      if (isSymbolEq(toks[k], ")") && depth > 0) { --depth; continue; }
      if (depth == 0 && isWordEq(toks[k], "AS") && k + 1 < closeParen)
        return parseTypeSpec(toks, k + 1, ctx, true).classified;
    }
    return {};
  }
  if (fnUpper == "COALESCE" || fnUpper == "IFNULL" || fnUpper == "NVL" || fnUpper == "NULLIF") {
    int depth = 0;
    std::size_t arg0End = closeParen;
    for (std::size_t k = openParen + 1; k < closeParen; ++k) {
      if (toks[k].kind == TokenKind::Comment) continue;
      if (isSymbolEq(toks[k], "(")) ++depth;
      else if (isSymbolEq(toks[k], ")") && depth > 0) --depth;
      else if (depth == 0 && isSymbolEq(toks[k], ",")) { arg0End = k; break; }
    }
    if (arg0End > openParen + 1) return inferExprTypeAtEnd(toks, arg0End, ctx, localSyms);
  }
  return {};
}

ClassifiedType inferExprTypeAtEnd(const std::vector<Token> &toks,
                                  std::size_t endIdx,
                                  const CompletionContext &ctx,
                                  const std::vector<ProceduralLocalSymbol> *localSyms) {
  const auto lastOpt = prevNonComment(toks, endIdx);
  if (!lastOpt) return {};
  const Token &last = toks[*lastOpt];
  if (last.kind == TokenKind::String) {
    if (const auto prevOpt = prevNonComment(toks, *lastOpt)) {
      if (isWordEq(toks[*prevOpt], "DATE")) return {ValueType::Unknown, TypeFamily::Date};
      if (isWordEq(toks[*prevOpt], "TIME")) return {ValueType::Unknown, TypeFamily::Time};
      if (isWordEq(toks[*prevOpt], "TIMESTAMP") || isWordEq(toks[*prevOpt], "DATETIME"))
        return {ValueType::Unknown, TypeFamily::Timestamp};
    }
    return {ValueType::String, TypeFamily::VarCharacter};
  }
  if (last.kind == TokenKind::Number) {
    const bool isFrac = last.value.find_first_of(".eE") != std::string::npos;
    return isFrac ? ClassifiedType{ValueType::Decimal, TypeFamily::Decimal}
                  : ClassifiedType{ValueType::Integer, TypeFamily::Integer};
  }
  if (isWordEq(last, "TRUE") || isWordEq(last, "FALSE")) return {ValueType::Boolean, TypeFamily::Boolean};
  if (isWordEq(last, "CURRENT_DATE") || isWordEq(last, "SYSDATE")) return {ValueType::Unknown, TypeFamily::Date};
  if (isWordEq(last, "CURRENT_TIME")) return {ValueType::Unknown, TypeFamily::Time};
  if (isWordEq(last, "CURRENT_TIMESTAMP") || isWordEq(last, "SYSTIMESTAMP") || isWordEq(last, "LOCALTIMESTAMP"))
    return {ValueType::Unknown, TypeFamily::Timestamp};
  if (isSymbolEq(last, ")")) {
    const auto openOpt = findMatchingOpenParen(toks, *lastOpt);
    if (!openOpt) return {};
    if (const auto fnOpt = prevNonComment(toks, *openOpt); fnOpt && toks[*fnOpt].kind == TokenKind::Word)
      return inferFunctionReturnType(toUpperAscii(toks[*fnOpt].value), toks, *openOpt, *lastOpt, ctx, localSyms);
    return {};
  }
  if (last.kind == TokenKind::Parameter || last.kind == TokenKind::Variable)
    return lookupVariableOrColumnType({last.value}, ctx, localSyms);
  if (isIdentToken(last)) {
    std::vector<std::string> parts{last.value};
    std::size_t pos = *lastOpt;
    while (const auto dotOpt = prevNonComment(toks, pos)) {
      if (!isSymbolEq(toks[*dotOpt], ".")) break;
      const auto qOpt = prevNonComment(toks, *dotOpt);
      if (!qOpt || !isIdentToken(toks[*qOpt])) break;
      parts.push_back(toks[*qOpt].value);
      pos = *qOpt;
    }
    std::reverse(parts.begin(), parts.end());
    return lookupVariableOrColumnType(parts, ctx, localSyms);
  }
  return {};
}

ExpectedTypeHint hintFromClassified(const ClassifiedType &ct, std::string reason, int argIndex = -1) {
  ExpectedTypeHint h;
  h.valueType = ct.valueType;
  h.typeFamily = ct.typeFamily;
  h.reason = std::move(reason);
  h.argIndex = argIndex;
  h.strictNumeric = isNumericTypeCategory(ct.typeFamily) || isNumericCategory(ct.valueType);
  h.booleanContext = !h.strictNumeric && (ct.typeFamily == TypeFamily::Boolean || ct.valueType == ValueType::Boolean);
  h.stringContext = !h.strictNumeric && !h.booleanContext && (isStringTypeCategory(ct.typeFamily) || ct.valueType == ValueType::String);
  h.temporalContext = !h.strictNumeric && !h.booleanContext && !h.stringContext && isTemporalTypeCategory(ct.typeFamily);
  return h;
}

struct EnclosingCallInfo {
  std::size_t openParen = 0;
  std::string funcNameUpper;
  int argIndex = 0;
  std::size_t arg0End = 0;
};

std::optional<EnclosingCallInfo> findEnclosingCall(const std::vector<Token> &toks) {
  std::size_t depth = 0;
  int commas = 0;
  for (std::size_t i = toks.size(); i > 0;) {
    const auto &t = toks[--i];
    if (t.kind == TokenKind::Comment) continue;
    if (isSymbolEq(t, ";")) return std::nullopt;
    if (isSymbolEq(t, ")")) { ++depth; continue; }
    if (isSymbolEq(t, "(")) {
      if (depth > 0) { --depth; continue; }
      const auto fnOpt = prevNonComment(toks, i);
      if (!fnOpt || toks[*fnOpt].kind != TokenKind::Word) return std::nullopt;
      EnclosingCallInfo info{i, toUpperAscii(toks[*fnOpt].value), commas, 0};
      if (commas >= 1) {
        int fd = 0;
        for (std::size_t k = i + 1; k < toks.size(); ++k) {
          if (toks[k].kind == TokenKind::Comment) continue;
          if (isSymbolEq(toks[k], "(")) ++fd;
          else if (isSymbolEq(toks[k], ")") && fd > 0) --fd;
          else if (fd == 0 && isSymbolEq(toks[k], ",")) { info.arg0End = k; break; }
        }
      }
      return info;
    }
    if (depth == 0 && isSymbolEq(t, ",")) ++commas;
  }
  return std::nullopt;
}

struct CandidateTypeInfo {
  ClassifiedType classified;
  bool known = false, isNumeric = false, isInteger = false, isString = false;
  bool isBoolean = false, isTemporal = false, isBinary = false;
};

CandidateTypeInfo inspectCandidateType(const CompletionItem &item, DialectFamily family) {
  CandidateTypeInfo info;
  if (item.kind == CompletionKind::Function) {
    const std::string fn = toUpperAscii(item.label);
    if (isIntResultFunction(fn)) {
      info.known = info.isNumeric = info.isInteger = true;
      info.classified = {ValueType::Integer, TypeFamily::Integer};
    } else if (isNumericResultFunction(fn)) {
      info.known = info.isNumeric = true;
      info.classified = {ValueType::Decimal, TypeFamily::Numeric};
    } else if (isStringResultFunction(fn)) {
      info.known = info.isString = true;
      info.classified = {ValueType::String, TypeFamily::VarCharacter};
    } else if (isTemporalResultFunction(fn)) {
      info.known = info.isTemporal = true;
      info.classified = (fn == "CURRENT_DATE" || fn == "TO_DATE") ? ClassifiedType{ValueType::Unknown, TypeFamily::Date}
                      : fn == "CURRENT_TIME" ? ClassifiedType{ValueType::Unknown, TypeFamily::Time}
                                             : ClassifiedType{ValueType::Unknown, TypeFamily::Timestamp};
    } else if (const auto *sig = findFunctionSignature(fn, family)) {
      ClassifiedType ct{};
      switch (sig->returnRule) {
      case ReturnTypeRule::Integer: ct = {ValueType::Integer, TypeFamily::Integer}; break;
      case ReturnTypeRule::Decimal:
      case ReturnTypeRule::Floating: ct = {ValueType::Decimal, TypeFamily::Numeric}; break;
      case ReturnTypeRule::String: ct = {ValueType::String, TypeFamily::VarCharacter}; break;
      case ReturnTypeRule::Boolean: ct = {ValueType::Boolean, TypeFamily::Boolean}; break;
      case ReturnTypeRule::Date: ct = {ValueType::Unknown, TypeFamily::Date}; break;
      case ReturnTypeRule::Time: ct = {ValueType::Unknown, TypeFamily::Time}; break;
      case ReturnTypeRule::Timestamp: ct = {ValueType::Unknown, TypeFamily::Timestamp}; break;
      case ReturnTypeRule::Binary: ct = {ValueType::Binary, TypeFamily::VarBinary}; break;
      default:
        if (!sig->returnTypeLabel.empty()) ct = classifySqlTypeText(sig->returnTypeLabel);
        break;
      }
      if (ct.known()) {
        info.classified = ct;
        info.known = true;
        const auto tf = ct.typeFamily;
        info.isNumeric = tf == TypeFamily::Integer || tf == TypeFamily::Numeric || tf == TypeFamily::Decimal || tf == TypeFamily::Floating || isNumericCategory(ct.valueType);
        info.isInteger = ct.valueType == ValueType::Integer || tf == TypeFamily::Integer;
        info.isString = tf == TypeFamily::String || tf == TypeFamily::Character || tf == TypeFamily::VarCharacter || ct.valueType == ValueType::String;
        info.isBoolean = ct.valueType == ValueType::Boolean || tf == TypeFamily::Boolean;
        info.isTemporal = tf == TypeFamily::Date || tf == TypeFamily::Time || tf == TypeFamily::Timestamp || tf == TypeFamily::Interval;
        info.isBinary = tf == TypeFamily::Bytes || tf == TypeFamily::Binary || tf == TypeFamily::VarBinary || ct.valueType == ValueType::Binary;
      }
    }
    return info;
  }
  const std::string_view detail = item.detail;
  for (std::size_t pos = 0; pos <= detail.size();) {
    const auto next = detail.find(kDetailSep, pos);
    const std::string_view seg = trimAscii(next == std::string_view::npos ? detail.substr(pos) : detail.substr(pos, next - pos));
    if (!seg.empty() && !asciiEqUpper(seg, "TYPE UNKNOWN") && !asciiEqUpper(seg, "PRIMARY KEY") &&
        !asciiEqUpper(seg, "IDX") && !asciiEqUpper(seg, "CACHED") && !asciiEqUpper(seg, "LOCAL VARIABLE") &&
        !asciiEqUpper(seg, "ROUTINE PARAMETER") && !asciiEqUpper(seg, "CURSOR") && !asciiEqUpper(seg, "MATCH")) {
      const ClassifiedType ct = classifySqlTypeText(seg);
      if (ct.known()) {
        info.classified = ct;
        info.known = true;
        info.isNumeric = isNumericTypeCategory(ct.typeFamily) || isNumericCategory(ct.valueType);
        info.isInteger = ct.valueType == ValueType::Integer || ct.typeFamily == TypeFamily::Integer;
        info.isString = isStringTypeCategory(ct.typeFamily) || ct.valueType == ValueType::String;
        info.isBoolean = ct.valueType == ValueType::Boolean || ct.typeFamily == TypeFamily::Boolean;
        info.isTemporal = isTemporalTypeCategory(ct.typeFamily);
        info.isBinary = isBinaryTypeCategory(ct.typeFamily) || ct.valueType == ValueType::Binary;
        return info;
      }
    }
    if (next == std::string_view::npos) break;
    pos = next + kDetailSep.size();
  }
  return info;
}

class ProceduralLocalSymbolProvider final : public ICompletionProvider {
public:
  std::string_view id() const override { return "procedural_local_symbols"; }
  CompletionStage stage() const override { return CompletionStage::ScopeSymbols; }
  // Run after cst_scope_symbols (100) so existing CST symbol priority/trace
  // stays intact while filling %TYPE, %ROWTYPE, CURSOR, FOR iterators, SET @var,
  // and SELECT ... INTO across PL/SQL, Dameng, PL/pgSQL, T-SQL, and MySQL.
  int priority() const override { return 90; }

  void provide(const CompletionContext &ctx, CompletionSink &sink) const override {
    if (ctx.quotedPrefix || (ctx.qualifier && !ctx.qualifier->empty())) return;
    if (ctx.siteKind == CompletionSiteKind::Relation || ctx.siteKind == CompletionSiteKind::Type ||
        ctx.siteKind == CompletionSiteKind::CreateObject || ctx.siteKind == CompletionSiteKind::JoinColumn ||
        ctx.siteKind == CompletionSiteKind::WriteColumn || ctx.siteKind == CompletionSiteKind::CatalogObject ||
        ctx.siteKind == CompletionSiteKind::InspectionKeyword) return;
    const auto symbols = extractProceduralLocalSymbols(ctx);
    if (symbols.empty()) return;
    const auto hint = inferExpectedCompletionType(ctx);
    for (const auto &sym : symbols) {
      sink.checkBudget();
      if (sym.name.empty() || (ctx.parameterPrefix && sym.name.front() != '@')) continue;
      if (!sink.markShadowed(sym.name)) continue;
      std::string detail = sym.isParameter ? (sym.isOutput ? "routine parameter (OUT)" : "routine parameter")
                         : sym.isCursor    ? "cursor"
                         : sym.isIterator  ? "loop iterator" : "local variable";
      if (!sym.sqlTypeName.empty()) { detail += kDetailSep; detail += sym.sqlTypeName; }
      const bool preserveSigil = sym.name.front() == '@';
      const std::string insert = preserveSigil ? sym.name : sink.formatIdentifier(sym.name, false);
      int prio = sym.isParameter ? 146 : sym.isIterator ? 144 : sym.isCursor ? 140 : 142;
      if (hint.hasHint() && (sym.valueType != ValueType::Unknown || sym.typeFamily != TypeFamily::Unknown))
        prio += scoreExpectedTypeCompatibility(hint.valueType, hint.typeFamily, sym.valueType, sym.typeFamily, ctx.prefix.empty());
      sink.emit(sym.name, insert, std::move(detail), sym.kind, prio, std::string::npos, 0,
                std::nullopt, (ctx.parameterPrefix && preserveSigil) ? std::string_view(sym.name) : std::string_view{});
    }
  }
};

} // namespace

std::vector<ProceduralLocalSymbol> extractProceduralLocalSymbols(const CompletionContext &ctx) {
  std::vector<ProceduralLocalSymbol> out;
  if (ctx.source.empty() || ctx.source.size() > kMaxProceduralScanBytes) return out;
  const std::vector<Token> toks = scanSqlTokens(ctx.source, ctx.source.size());
  if (toks.empty() || !looksLikeRoutineSource(toks, ctx)) return out;
  const std::size_t cursorPos = std::min(ctx.cursor, ctx.source.size());
  std::unordered_map<std::string, std::size_t> index;

  // 1. Formal parameters from CREATE FUNCTION/PROCEDURE/PROC headers.
  for (std::size_t i = 0; i < toks.size() && toks[i].range.begin <= cursorPos; ++i) {
    if (!isWordEq(toks[i], "FUNCTION") && !isWordEq(toks[i], "PROCEDURE") && !isWordEq(toks[i], "PROC")) continue;
    std::size_t j = i + 1;
    while (j < toks.size() && isIdentToken(toks[j])) {
      if (++j < toks.size() && isSymbolEq(toks[j], ".")) { ++j; continue; }
      break;
    }
    if (j < toks.size() && isSymbolEq(toks[j], "(")) {
      int depth = 1;
      std::size_t k = j + 1;
      while (k < toks.size() && depth > 0) {
        if (isSymbolEq(toks[k], "(")) ++depth;
        else if (isSymbolEq(toks[k], ")")) --depth;
        ++k;
      }
      if (depth == 0) parseParamList(toks, j, k - 1, ctx, out, index);
    } else if (j < toks.size() && toks[j].kind == TokenKind::Parameter &&
               !toks[j].value.empty() && toks[j].value.front() == '@') {
      parseTsqlUnparenParams(toks, j, ctx, out, index);
    }
  }

  // 2. DECLARE / AS / IS declarations, CURSORs, FOR iterators, SET @var, SELECT ... INTO.
  bool inDeclareBlock = false;
  int blockDepth = 0;
  for (std::size_t i = 0; i < toks.size() && toks[i].range.begin <= cursorPos; ++i) {
    const Token &tok = toks[i];
    if (tok.kind == TokenKind::Word) {
      const std::string u = toUpperAscii(tok.value);
      if (u == "CURSOR" && i + 1 < toks.size() && isIdentToken(toks[i + 1])) {
        if (!isReservedNonDeclWord(toUpperAscii(toks[i + 1].value)))
          upsertSymbol(out, index, {toks[i + 1].value, "CURSOR", ValueType::Unknown, TypeFamily::Unknown,
                                    CompletionKind::Cursor, false, false, true, false});
        continue;
      }
      if (u == "GO") {
        // Batch separator resets T-SQL batch-local @variables (keep routine parameters).
        out.erase(std::remove_if(out.begin(), out.end(), [](const ProceduralLocalSymbol &s) {
          return s.kind == CompletionKind::Variable && !s.name.empty() && s.name.front() == '@' &&
                 !(s.name.size() >= 2 && s.name[1] == '@');
        }), out.end());
        index.clear();
        for (std::size_t idx = 0; idx < out.size(); ++idx) index[toUpperAscii(out[idx].name)] = idx;
        continue;
      }
      if (u == "DECLARE" && i + 1 < toks.size()) {
        if (toks[i + 1].kind == TokenKind::Parameter && !toks[i + 1].value.empty() && toks[i + 1].value.front() == '@') {
          std::vector<ProceduralLocalSymbol> pendingVars;
          std::size_t cur = i + 1;
          bool stmtEnded = false;
          for (; cur < toks.size() && toks[cur].range.begin < cursorPos && !isSymbolEq(toks[cur], ";");) {
            if (toks[cur].kind != TokenKind::Parameter || toks[cur].value.empty() || toks[cur].value.front() != '@') break;
            const std::string vName = toks[cur].value;
            const ParsedType pt = parseTypeSpec(toks, cur + 1, ctx, true);
            pendingVars.push_back({vName, pt.text, pt.classified.valueType, pt.classified.typeFamily,
                                   CompletionKind::Variable, false, false, false, false});
            cur = pt.nextIndex;
            for (int d = 0; cur < toks.size() && toks[cur].range.begin < cursorPos; ++cur) {
              if (isSymbolEq(toks[cur], "(")) ++d;
              else if (isSymbolEq(toks[cur], ")") && d > 0) --d;
              else if (d == 0 && (isSymbolEq(toks[cur], ",") || isSymbolEq(toks[cur], ";"))) break;
            }
            if (cur < toks.size() && isSymbolEq(toks[cur], ";") && toks[cur].range.begin < cursorPos) {
              stmtEnded = true;
              break;
            }
            if (cur < toks.size() && isSymbolEq(toks[cur], ",")) { ++cur; continue; }
            break;
          }
          if (cur < toks.size() && isSymbolEq(toks[cur], ";") && toks[cur].range.begin < cursorPos)
            stmtEnded = true;
          if (stmtEnded) {
            for (auto &sv : pendingVars) upsertSymbol(out, index, std::move(sv));
            i = cur;
          }
          continue;
        }
        if (i + 2 < toks.size() && isIdentToken(toks[i + 1]) &&
            (isWordEq(toks[i + 2], "CURSOR") ||
             (i + 3 < toks.size() && (isWordEq(toks[i + 2], "LOCAL") || isWordEq(toks[i + 2], "GLOBAL")) &&
              isWordEq(toks[i + 3], "CURSOR")))) {
          upsertSymbol(out, index, {toks[i + 1].value, "CURSOR", ValueType::Unknown, TypeFamily::Unknown,
                                    CompletionKind::Cursor, false, false, true, false});
          continue;
        }
        if (isIdentToken(toks[i + 1]) && !isReservedNonDeclWord(toUpperAscii(toks[i + 1].value))) {
          std::vector<std::string> varNames;
          std::size_t cur = i + 1;
          while (cur < toks.size() && isIdentToken(toks[cur]) && !isReservedNonDeclWord(toUpperAscii(toks[cur].value))) {
            varNames.push_back(toks[cur++].value);
            if (cur < toks.size() && isSymbolEq(toks[cur], ",")) { ++cur; continue; }
            break;
          }
          if (cur < toks.size() && isWordEq(toks[cur], "CONSTANT")) ++cur;
          if (!varNames.empty() && cur < toks.size() && !isWordEq(toks[cur], "CONDITION") && !isWordEq(toks[cur], "HANDLER")) {
            const ParsedType pt = parseTypeSpec(toks, cur, ctx, false);
            if (!pt.text.empty()) {
              for (auto &vName : varNames)
                upsertSymbol(out, index, {std::move(vName), pt.text, pt.classified.valueType, pt.classified.typeFamily,
                                          CompletionKind::Variable, false, false, false, false});
            }
          }
          inDeclareBlock = true;
          continue;
        }
      }
      if ((u == "AS" || u == "IS") && i + 1 < toks.size() && !isDollarTag(toks[i + 1])) {
        if (!inDeclareBlock && blockDepth == 0 && i > 0 && !isWordEq(toks[i - 1], "CURSOR")) inDeclareBlock = true;
        continue;
      }
      if (u == "BEGIN") { inDeclareBlock = false; ++blockDepth; continue; }
      if (u == "END" && blockDepth > 0) { --blockDepth; continue; }
      if (u == "FOR" && i + 2 < toks.size() && isIdentToken(toks[i + 1]) && isWordEq(toks[i + 2], "IN") &&
          !isReservedNonDeclWord(toUpperAscii(toks[i + 1].value))) {
        std::size_t rhs = i + 3;
        if (rhs < toks.size() && isWordEq(toks[rhs], "REVERSE")) ++rhs;
        const bool isRange = (rhs + 1 < toks.size() && isSymbolEq(toks[rhs + 1], "..")) ||
                             (rhs < toks.size() && toks[rhs].kind == TokenKind::Number);
        upsertSymbol(out, index, {toks[i + 1].value, isRange ? "INTEGER" : "RECORD",
                                  isRange ? ValueType::Integer : ValueType::Unknown,
                                  isRange ? TypeFamily::Integer : TypeFamily::Unknown,
                                  CompletionKind::Variable, false, false, false, true});
        continue;
      }
      if (u == "SET" && i + 2 < toks.size() && toks[i + 1].kind == TokenKind::Parameter &&
          !toks[i + 1].value.empty() && toks[i + 1].value.front() == '@' &&
          (isSymbolEq(toks[i + 2], "=") || isSymbolEq(toks[i + 2], ":="))) {
        std::size_t rhsEnd = i + 3;
        while (rhsEnd < toks.size() && !isSymbolEq(toks[rhsEnd], ";") && !isSymbolEq(toks[rhsEnd], ",")) ++rhsEnd;
        const ClassifiedType ct = (rhsEnd > i + 3 && rhsEnd <= i + 5) ? inferExprTypeAtEnd(toks, rhsEnd, ctx, &out) : ClassifiedType{};
        std::string tname = ct.valueType == ValueType::Integer ? "INTEGER"
                          : ct.valueType == ValueType::Decimal ? "DECIMAL"
                          : ct.valueType == ValueType::String  ? "VARCHAR"
                          : ct.valueType == ValueType::Boolean ? "BOOLEAN"
                          : ct.typeFamily == TypeFamily::Date  ? "DATE"
                          : ct.typeFamily == TypeFamily::Timestamp ? "TIMESTAMP" : "";
        upsertSymbol(out, index, {toks[i + 1].value, std::move(tname), ct.valueType, ct.typeFamily,
                                  CompletionKind::Variable, false, false, false, false});
        continue;
      }
      if (u == "INTO" && i > 0 && i + 1 < toks.size() &&
          !isWordEq(toks[i - 1], "INSERT") && !isWordEq(toks[i - 1], "REPLACE") && !isWordEq(toks[i - 1], "MERGE")) {
        std::size_t cur = isWordEq(toks[i + 1], "STRICT") ? i + 2 : i + 1;
        while (cur < toks.size() && toks[cur].range.begin <= cursorPos) {
          const Token &vt = toks[cur];
          if (isWordEq(vt, "FROM") || isWordEq(vt, "WHERE") || isSymbolEq(vt, ";") ||
              isWordEq(vt, "OUTFILE") || isWordEq(vt, "DUMPFILE")) break;
          if (isIdentToken(vt) || vt.kind == TokenKind::Parameter) {
            const std::string vName = stripLeadingColon(vt.value);
            if (!isReservedNonDeclWord(toUpperAscii(vName)))
              upsertSymbol(out, index, {vName, {}, ValueType::Unknown, TypeFamily::Unknown,
                                        CompletionKind::Variable, false, false, false, false});
          }
          if (++cur < toks.size() && isSymbolEq(toks[cur], ",")) { ++cur; continue; }
          break;
        }
        continue;
      }
    }
    if (inDeclareBlock && isIdentToken(tok) &&
        (i == 0 || isSymbolEq(toks[i - 1], ";") || isWordEq(toks[i - 1], "DECLARE") ||
         isWordEq(toks[i - 1], "AS") || isWordEq(toks[i - 1], "IS") || isDollarTag(toks[i - 1])) &&
        !isReservedNonDeclWord(toUpperAscii(tok.value))) {
      std::size_t typeIdx = (i + 1 < toks.size() && isWordEq(toks[i + 1], "CONSTANT")) ? i + 2 : i + 1;
      if (typeIdx < toks.size() && isIdentToken(toks[typeIdx])) {
        const ParsedType pt = parseTypeSpec(toks, typeIdx, ctx, false);
        if (!pt.text.empty() && (pt.classified.known() || pt.text.find('%') != std::string::npos))
          upsertSymbol(out, index, {tok.value, pt.text, pt.classified.valueType, pt.classified.typeFamily,
                                    CompletionKind::Variable, false, false, false, false});
      }
    }
  }
  return out;
}

ExpectedTypeHint inferExpectedCompletionType(const CompletionContext &ctx) {
  std::vector<Token> scanned;
  const std::vector<Token> *beforePtr = ctx.beforeTokens;
  if (!beforePtr || beforePtr->empty()) {
    scanned = scanSqlTokens(ctx.source, std::min(ctx.cursor, ctx.source.size()));
    beforePtr = &scanned;
  }
  const auto &before = *beforePtr;
  auto cstFallback = [&]() -> ExpectedTypeHint {
    if (ctx.cstContext &&
        (ctx.cstContext->expectedType != ValueType::Unknown || ctx.cstContext->expectedTypeFamily != TypeFamily::Unknown))
      return hintFromClassified({ctx.cstContext->expectedType, ctx.cstContext->expectedTypeFamily}, "expected type from CST context");
    return {};
  };
  const auto lastOpt = prevNonComment(before, before.size());
  if (!lastOpt) return cstFallback();
  const std::size_t lastIdx = *lastOpt;
  const Token &last = before[lastIdx];

  auto makeIntHint = [](std::string reason, int argIndex = -1) {
    return ExpectedTypeHint{ValueType::Integer, TypeFamily::Integer, std::move(reason), true, false, false, false, argIndex};
  };
  auto makeNumHint = [](std::string reason, int argIndex = -1) {
    return ExpectedTypeHint{ValueType::Decimal, TypeFamily::Numeric, std::move(reason), true, false, false, false, argIndex};
  };
  auto makeStrHint = [](std::string reason, int argIndex = -1) {
    return ExpectedTypeHint{ValueType::String, TypeFamily::VarCharacter, std::move(reason), false, false, true, false, argIndex};
  };
  auto makeBoolHint = [](std::string reason) {
    return ExpectedTypeHint{ValueType::Boolean, TypeFamily::Boolean, std::move(reason), false, true, false, false, -1};
  };
  auto makeTempHint = [](std::string reason, int argIndex = -1) {
    return ExpectedTypeHint{ValueType::Unknown, TypeFamily::Timestamp, std::move(reason), false, false, false, true, argIndex};
  };

  // 1. LIMIT / OFFSET / FETCH FIRST|NEXT / TOP -> strict integer.
  if (isWordEq(last, "LIMIT") || isWordEq(last, "OFFSET") || isWordEq(last, "TOP"))
    return makeIntHint(toUpperAscii(last.value) + " expects integer");
  if ((isWordEq(last, "FIRST") || isWordEq(last, "NEXT")) && lastIdx > 0) {
    if (const auto prevOpt = prevNonComment(before, lastIdx); prevOpt && isWordEq(before[*prevOpt], "FETCH"))
      return makeIntHint("FETCH FIRST/NEXT expects integer");
  }

  std::optional<std::vector<ProceduralLocalSymbol>> localSymsCache;
  auto getLocalSyms = [&]() -> const std::vector<ProceduralLocalSymbol> * {
    if (!localSymsCache) localSymsCache = extractProceduralLocalSymbols(ctx);
    return localSymsCache->empty() ? nullptr : &*localSymsCache;
  };

  // 2. IN (...) and function call argument positions.
  if (const auto callInfo = findEnclosingCall(before)) {
    const auto &fn = callInfo->funcNameUpper;
    if (fn == "IN") {
      if (const auto fnTokOpt = prevNonComment(before, callInfo->openParen)) {
        std::size_t lhsEnd = *fnTokOpt;
        if (const auto maybeNot = prevNonComment(before, lhsEnd); maybeNot && isWordEq(before[*maybeNot], "NOT"))
          lhsEnd = *maybeNot;
        const auto ct = inferExprTypeAtEnd(before, lhsEnd, ctx, getLocalSyms());
        if (ct.known()) return hintFromClassified(ct, "IN list expects value matching left operand", callInfo->argIndex);
      }
    }
    static constexpr std::array<std::string_view, 26> kNumArgFns{{
        "ABS", "AVG", "CEIL", "CEILING", "COS", "EXP", "FLOOR", "LN",
        "LOG", "LOG10", "MOD", "POW", "POWER", "ROUND", "SIGN", "SIN",
        "SQRT", "STDDEV", "STDDEV_POP", "STDDEV_SAMP", "SUM", "TAN", "TRUNCATE", "VARIANCE",
        "VAR_POP", "VAR_SAMP"}};
    static_assert(isSortedWords(kNumArgFns));
    static constexpr std::array<std::string_view, 25> kStrArgFns{{
        "BTRIM", "CHARACTER_LENGTH", "CHAR_LENGTH", "CONCAT", "CONCAT_WS", "INITCAP", "INSTR", "LCASE",
        "LEFT", "LENGTH", "LOWER", "LPAD", "LTRIM", "REGEXP_REPLACE", "REPLACE", "REVERSE",
        "RIGHT", "RPAD", "RTRIM", "SPLIT_PART", "SUBSTR", "SUBSTRING", "TRIM", "UCASE",
        "UPPER"}};
    static_assert(isSortedWords(kStrArgFns));
    if (containsSortedWord(kNumArgFns, fn)) {
      return ((fn == "ROUND" || fn == "TRUNCATE") && callInfo->argIndex == 1)
                 ? makeIntHint(fn + " precision expects integer", 1)
                 : makeNumHint(fn + " expects numeric argument", callInfo->argIndex);
    }
    if (containsSortedWord(kStrArgFns, fn)) {
      const bool intArg = ((fn == "SUBSTR" || fn == "SUBSTRING" || fn == "LEFT" || fn == "RIGHT" || fn == "SPLIT_PART") && callInfo->argIndex >= 1) ||
                          ((fn == "LPAD" || fn == "RPAD") && callInfo->argIndex == 1);
      return intArg ? makeIntHint(fn + " position/length expects integer", callInfo->argIndex)
                    : makeStrHint(fn + " expects string argument", callInfo->argIndex);
    }
    if ((fn == "COALESCE" || fn == "NULLIF" || fn == "IFNULL" || fn == "NVL") &&
        callInfo->argIndex >= 1 && callInfo->arg0End > callInfo->openParen + 1) {
      const auto ct = inferExprTypeAtEnd(before, callInfo->arg0End, ctx, getLocalSyms());
      if (ct.known()) return hintFromClassified(ct, fn + " expects type matching argument 0", callInfo->argIndex);
    }
    if ((fn == "DATE_ADD" || fn == "DATE_SUB" || fn == "ADD_MONTHS" || fn == "MONTHS_BETWEEN" || fn == "DATEDIFF") &&
        (callInfo->argIndex == 0 || fn == "MONTHS_BETWEEN" || fn == "DATEDIFF"))
      return makeTempHint(fn + " expects temporal argument", callInfo->argIndex);
    if (fn == "DATE_TRUNC" && callInfo->argIndex == 1)
      return makeTempHint("DATE_TRUNC expects temporal argument", 1);
    if (fn == "EXTRACT" && isWordEq(last, "FROM"))
      return makeTempHint("EXTRACT expects temporal expression", 0);
    // Shared FunctionSignatureRegistry fallback for any registered function parameter.
    if (const auto *sig = findFunctionSignature(fn, dialectSpecFor(ctx.dialect).family)) {
      const int idx = callInfo->argIndex;
      if (idx >= 0 && !sig->params.empty()) {
        const std::size_t pIdx = static_cast<std::size_t>(idx) < sig->params.size()
                                     ? static_cast<std::size_t>(idx)
                                     : (sig->params.back().variadic ? sig->params.size() - 1 : sig->params.size());
        if (pIdx < sig->params.size() && sig->params[pIdx].type && sig->params[pIdx].type[0] != '\0') {
          const ClassifiedType ct = classifySqlTypeText(sig->params[pIdx].type);
          if (ct.known())
            return hintFromClassified(ct, fn + " parameter " + sig->params[pIdx].name + " expects " + sig->params[pIdx].type, idx);
        }
      }
    }
  }

  // 3. Pattern matching -> string context.
  if (isWordEq(last, "LIKE") || isWordEq(last, "ILIKE") || isWordEq(last, "REGEXP") || isWordEq(last, "RLIKE"))
    return makeStrHint(toUpperAscii(last.value) + " expects string pattern");
  if (isWordEq(last, "TO") && lastIdx > 0) {
    if (const auto prevOpt = prevNonComment(before, lastIdx); prevOpt && isWordEq(before[*prevOpt], "SIMILAR"))
      return makeStrHint("SIMILAR TO expects string pattern");
  }

  // 4. BETWEEN <cur> and BETWEEN low AND <cur>.
  if (isWordEq(last, "BETWEEN")) {
    const auto ct = inferExprTypeAtEnd(before, lastIdx, ctx, getLocalSyms());
    if (ct.known()) return hintFromClassified(ct, "BETWEEN expects value matching left operand");
  }
  if (isWordEq(last, "AND") && lastIdx >= 2) {
    if (const auto lowOpt = prevNonComment(before, lastIdx)) {
      if (const auto btwOpt = prevNonComment(before, *lowOpt); btwOpt && isWordEq(before[*btwOpt], "BETWEEN")) {
        const auto ct = inferExprTypeAtEnd(before, *btwOpt, ctx, getLocalSyms());
        if (ct.known()) return hintFromClassified(ct, "BETWEEN upper bound expects type matching left operand");
      }
    }
  }

  // 5. Binary comparisons & assignments.
  if (last.kind == TokenKind::Symbol && (isComparisonOpSym(last.value) || last.value == ":=")) {
    const auto ct = inferExprTypeAtEnd(before, lastIdx, ctx, getLocalSyms());
    if (ct.known()) return hintFromClassified(ct, last.value == ":=" ? "assignment expects matching type" : "comparison expects matching type");
  }

  // 6. Boolean condition context.
  if (isWordEq(last, "WHEN")) {
    const auto prevOpt = prevNonComment(before, lastIdx);
    if (!prevOpt || isWordEq(before[*prevOpt], "CASE"))
      return makeBoolHint("CASE WHEN expects boolean condition");
  }
  if (isWordEq(last, "IF") || isWordEq(last, "ELSIF") || isWordEq(last, "ELSEIF") ||
      isWordEq(last, "WHILE") || isWordEq(last, "ASSERT"))
    return makeBoolHint(toUpperAscii(last.value) + " expects boolean condition");

  return cstFallback();
}

void applyExpectedTypeRanking(const ExpectedTypeHint &hint,
                              std::vector<CompletionItem> &items,
                              std::string_view prefix) {
  if (!hint.hasHint() || items.empty()) return;
  const bool emptyPrefix = prefix.empty();
  const int strongBoost = emptyPrefix ? 16 : 8;
  const int compatBoost = emptyPrefix ? 8 : 4;
  const int mismatchPenalty = emptyPrefix ? 8 : 4;
  const bool expectNum = hint.strictNumeric || isNumericTypeCategory(hint.typeFamily) || isNumericCategory(hint.valueType);
  const bool expectInt = hint.valueType == ValueType::Integer || hint.typeFamily == TypeFamily::Integer;
  const bool expectStr = hint.stringContext || isStringTypeCategory(hint.typeFamily) || hint.valueType == ValueType::String;
  const bool expectBool = hint.booleanContext || hint.typeFamily == TypeFamily::Boolean || hint.valueType == ValueType::Boolean;
  const bool expectTemp = hint.temporalContext || isTemporalTypeCategory(hint.typeFamily);
  const bool expectBin = isBinaryTypeCategory(hint.typeFamily) || hint.valueType == ValueType::Binary;

  for (auto &item : items) {
    if (item.kind == CompletionKind::Keyword) {
      if (expectBool && (asciiEqUpper(item.label, "TRUE") || asciiEqUpper(item.label, "FALSE")))
        item.priority += strongBoost;
      continue;
    }
    if (item.kind != CompletionKind::Column && item.kind != CompletionKind::Variable &&
        item.kind != CompletionKind::RoutineParameter && item.kind != CompletionKind::Function) continue;
    const CandidateTypeInfo cand = inspectCandidateType(item, DialectFamily::Other);
    if (!cand.known) continue;
    int delta = 0;
    if (expectBool) delta = cand.isBoolean ? strongBoost : -mismatchPenalty;
    else if (expectTemp) delta = cand.isTemporal ? ((hint.typeFamily != TypeFamily::Unknown && cand.classified.typeFamily == hint.typeFamily) ? strongBoost : compatBoost) : -mismatchPenalty;
    else if (expectInt) delta = cand.isInteger ? strongBoost : cand.isNumeric ? compatBoost : -mismatchPenalty;
    else if (expectNum) delta = cand.isNumeric ? strongBoost : -mismatchPenalty;
    else if (expectStr) delta = cand.isString ? strongBoost : -mismatchPenalty;
    else if (expectBin) delta = cand.isBinary ? strongBoost : -mismatchPenalty;
    if (delta == 0) continue;
    item.priority += delta;
    if (delta >= compatBoost && item.detail.find(kMatchTag) == std::string::npos) item.detail += kMatchTag;
  }
}

void registerProceduralLocalSymbolProvider(CompletionProviderRegistry &registry) {
  registry.registerProvider(std::make_shared<ProceduralLocalSymbolProvider>());
}

} // namespace quesail::sql::compiler
