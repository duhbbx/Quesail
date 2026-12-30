#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#if defined(__MINGW32__) && defined(__GNUC__) && __GNUC__ < 9
#define QUESAIL_SQL_NO_STD_FILESYSTEM 1
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <filesystem>
#endif
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {

std::string trim(std::string_view value) {
  const auto first = value.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos)
    return {};
  return std::string(
      value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1));
}

std::string toLowerAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string escapeJson(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 4);
  for (unsigned char c : s) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\b': out += "\\b"; break;
    case '\f': out += "\\f"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default:
      if (c < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
        out += buf;
      } else {
        out.push_back(static_cast<char>(c));
      }
    }
  }
  return out;
}

// Minimal recursive-descent JSON reader for format configs (no Qt dependency).
class MiniJson {
public:
  enum class Type { Null, Bool, Number, String, Array, Object };
  struct Value {
    Type type = Type::Null;
    bool b = false;
    std::string s;
    std::vector<std::pair<std::string, Value>> obj;
  };

  explicit MiniJson(std::string_view src) : src_(src) {}

  bool parseObject(Value &out, std::string &err) {
    skipWs();
    if (!parseObj(out, err, 0))
      return false;
    skipWs();
    if (pos_ != src_.size()) {
      err = "unexpected trailing content in JSON format config";
      return false;
    }
    return true;
  }

private:
  std::string_view src_;
  std::size_t pos_ = 0;

  void skipWs() {
    while (pos_ < src_.size() &&
           (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' ||
            src_[pos_] == '\n'))
      ++pos_;
  }

  bool consume(char ch) {
    if (pos_ < src_.size() && src_[pos_] == ch) {
      ++pos_;
      return true;
    }
    return false;
  }

  bool parseString(std::string &out, std::string &err) {
    if (!consume('"')) {
      err = "expected '\"' in JSON format config";
      return false;
    }
    out.clear();
    while (pos_ < src_.size()) {
      const char c = src_[pos_++];
      if (c == '"')
        return true;
      if (c == '\\') {
        if (pos_ >= src_.size()) {
          err = "unterminated escape in JSON string";
          return false;
        }
        const char e = src_[pos_++];
        switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          if (pos_ + 4 > src_.size()) {
            err = "invalid unicode escape in JSON string";
            return false;
          }
          unsigned cp = 0;
          for (int i = 0; i < 4; ++i) {
            const char h = src_[pos_++];
            cp <<= 4;
            if (h >= '0' && h <= '9') cp |= static_cast<unsigned>(h - '0');
            else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned>(h - 'A' + 10);
            else {
              err = "invalid hex digit in unicode escape";
              return false;
            }
          }
          if (cp < 0x80) out.push_back(static_cast<char>(cp));
          else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
          } else {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
          }
          break;
        }
        default:
          err = "invalid escape sequence in JSON string";
          return false;
        }
      } else {
        out.push_back(c);
      }
    }
    err = "unterminated string in JSON format config";
    return false;
  }

  bool parseValue(Value &out, std::string &err, int depth) {
    if (depth > 8) {
      err = "JSON format config nesting too deep";
      return false;
    }
    skipWs();
    if (pos_ >= src_.size()) {
      err = "unexpected end of JSON format config";
      return false;
    }
    const char c = src_[pos_];
    if (c == '{')
      return parseObj(out, err, depth + 1);
    if (c == '"') {
      out.type = Type::String;
      return parseString(out.s, err);
    }
    if (src_.substr(pos_, 4) == "true") {
      pos_ += 4;
      out.type = Type::Bool;
      out.b = true;
      out.s = "true";
      return true;
    }
    if (src_.substr(pos_, 5) == "false") {
      pos_ += 5;
      out.type = Type::Bool;
      out.b = false;
      out.s = "false";
      return true;
    }
    if (src_.substr(pos_, 4) == "null") {
      pos_ += 4;
      out.type = Type::Null;
      return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      const std::size_t start = pos_;
      if (src_[pos_] == '-') ++pos_;
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
      if (pos_ < src_.size() && src_[pos_] == '.') {
        ++pos_;
        while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
      }
      out.type = Type::Number;
      out.s = std::string(src_.substr(start, pos_ - start));
      return true;
    }
    err = "unsupported value in JSON format config";
    return false;
  }

  bool parseObj(Value &out, std::string &err, int depth) {
    if (!consume('{')) {
      err = "expected '{' in JSON format config";
      return false;
    }
    out.type = Type::Object;
    out.obj.clear();
    skipWs();
    if (consume('}'))
      return true;
    for (;;) {
      skipWs();
      std::string key;
      if (!parseString(key, err))
        return false;
      skipWs();
      if (!consume(':')) {
        err = "expected ':' after key in JSON format config";
        return false;
      }
      Value val;
      if (!parseValue(val, err, depth))
        return false;
      out.obj.emplace_back(std::move(key), std::move(val));
      skipWs();
      if (consume('}'))
        return true;
      if (!consume(',')) {
        err = "expected ',' or '}' in JSON format config";
        return false;
      }
    }
  }
};

std::string canonicalOptionKey(std::string_view key) {
  static const std::map<std::string, std::string> kCanonical = [] {
    std::map<std::string, std::string> m;
    m["basedonstyle"] = "BasedOnStyle";
    m["alignassignments"] = "AlignAssignments";
    for (const auto &d : formatStyleSchema()) {
      m[toLowerAscii(d.key)] = d.key;
    }
    return m;
  }();
  if (const auto it = kCanonical.find(toLowerAscii(key)); it != kCanonical.end())
    return it->second;
  return std::string(key);
}

bool applySingleOption(const std::string &key,
                       const std::string &value,
                       const std::unordered_set<std::string> &seen,
                       FormatStyle &style,
                       std::string &errorOut) {
  auto parseUint = [&](unsigned min, unsigned max, unsigned &out) -> bool {
    if (value.empty() ||
        value.find_first_not_of("0123456789") != std::string::npos) {
      errorOut = "expected unsigned integer in SQL format config";
      return false;
    }
    const auto parsed = compiler::parseStrictUlong(value);
    if (!parsed) {
      errorOut = "SQL format option is out of range";
      return false;
    }
    const unsigned long number = *parsed;
    if (number < min || number > max) {
      errorOut = "SQL format option is out of range";
      return false;
    }
    out = static_cast<unsigned>(number);
    return true;
  };
  auto parseBool = [&](bool &out) -> bool {
    if (value == "true") { out = true; return true; }
    if (value == "false") { out = false; return true; }
    errorOut = "expected true or false in SQL format config";
    return false;
  };
  auto parseList = [&](ListLayout &out) -> bool {
    if (value == "Inline") { out = ListLayout::Inline; return true; }
    if (value == "Fit") { out = ListLayout::Fit; return true; }
    if (value == "Vertical") { out = ListLayout::Vertical; return true; }
    errorOut = "expected Inline, Fit or Vertical";
    return false;
  };
  auto parseCase = [&](KeywordCase &out) -> bool {
    if (value == "Upper") { out = KeywordCase::Upper; return true; }
    if (value == "Lower") { out = KeywordCase::Lower; return true; }
    if (value == "Preserve") { out = KeywordCase::Preserve; return true; }
    if (value == "Capitalize") { out = KeywordCase::Capitalize; return true; }
    errorOut = "invalid case option";
    return false;
  };

  if (key == "BasedOnStyle")
    return true;
  if (key == "AlignAssignments") {
    bool align = false;
    if (!parseBool(align)) return false;
    if (!seen.count("AssignmentAlignment"))
      style.assignmentAlignment = align ? AssignmentAlignment::Equals : AssignmentAlignment::None;
    return true;
  }
  if (key == "AssignmentAlignment") {
    if (value == "None") style.assignmentAlignment = AssignmentAlignment::None;
    else if (value == "Equals") style.assignmentAlignment = AssignmentAlignment::Equals;
    else if (value == "EqualsAndValues") style.assignmentAlignment = AssignmentAlignment::EqualsAndValues;
    else { errorOut = "expected None, Equals or EqualsAndValues"; return false; }
    return true;
  }
#define UINT_OPT(name, field, min, max)                                        \
  if (key == name) { return parseUint(min, max, style.field); }
  UINT_OPT("IndentWidth", indentWidth, 1, 8)
  UINT_OPT("ContinuationIndentWidth", continuationIndentWidth, 0, 16)
  UINT_OPT("TabWidth", tabWidth, 1, 8)
  UINT_OPT("ColumnLimit", columnLimit, 0, 240)
  UINT_OPT("BlankLinesBetweenStatements", blankLinesBetweenStatements, 0, 3)
  UINT_OPT("MaxEmptyLines", maxEmptyLines, 0, 3)
  UINT_OPT("RoutineMaxEmptyLines", routineMaxEmptyLines, 0, 3)
  UINT_OPT("RiverWidth", riverWidth, 0, 24)
  UINT_OPT("BlankLinesAroundSetOperator", blankLinesAroundSetOperator, 0, 2)
  UINT_OPT("ShortStatementSingleLineLimit", shortStatementSingleLineLimit, 0, 240)
  UINT_OPT("InListItemsPerLine", inListItemsPerLine, 0, 20)
#undef UINT_OPT
#define BOOL_OPT(name, field)                                                  \
  if (key == name) { return parseBool(style.field); }
  BOOL_OPT("UseTabs", useTabs)
  BOOL_OPT("BreakBeforeClauses", breakBeforeClauses)
  BOOL_OPT("BreakBeforeJoin", breakBeforeJoin)
  BOOL_OPT("BreakBeforeJoinOn", breakBeforeJoinOn)
  BOOL_OPT("IndentJoin", indentJoin)
  BOOL_OPT("BreakBeforeBooleanOperators", breakBeforeBooleanOperators)
  BOOL_OPT("BreakBeforeSetOperator", breakBeforeSetOperator)
  BOOL_OPT("IndentSubqueries", indentSubqueries)
  BOOL_OPT("IndentCaseBranches", indentCaseBranches)
  BOOL_OPT("SpacesAroundOperators", spacesAroundOperators)
  BOOL_OPT("SpaceAfterComma", spaceAfterComma)
  BOOL_OPT("SpacesInParentheses", spacesInParentheses)
  BOOL_OPT("SpaceBeforeFunctionParen", spaceBeforeFunctionParen)
  BOOL_OPT("BreakAfterOpeningParen", breakAfterOpeningParen)
  BOOL_OPT("BreakBeforeClosingParen", breakBeforeClosingParen)
  BOOL_OPT("AlignAliases", alignAliases)
  BOOL_OPT("AlignDdlColumns", alignDdlColumns)
  BOOL_OPT("AlignCaseWhen", alignCaseWhen)
  BOOL_OPT("AlignDeclareVariables", alignDeclareVariables)
  BOOL_OPT("BreakWindowClauses", breakWindowClauses)
  BOOL_OPT("BreakBooleanGroups", breakBooleanGroups)
  BOOL_OPT("AlignTrailingComments", alignTrailingComments)
  BOOL_OPT("FormatRoutineBodies", formatRoutineBodies)
  BOOL_OPT("RespectFormatDirectives", respectFormatDirectives)
  BOOL_OPT("FinalNewline", finalNewline)
  BOOL_OPT("BreakBeforeSemicolon", breakBeforeSemicolon)
#undef BOOL_OPT
#define LIST_OPT(name, field)                                                  \
  if (key == name) { return parseList(style.field); }
  LIST_OPT("SelectList", selectList)
  LIST_OPT("InsertColumns", insertColumns)
  LIST_OPT("ValuesRows", valuesRows)
  LIST_OPT("UpdateAssignments", updateAssignments)
  LIST_OPT("DdlColumns", ddlColumns)
  LIST_OPT("DdlOptions", ddlOptions)
  LIST_OPT("RoutineParameters", routineParameters)
  LIST_OPT("FunctionArguments", functionArguments)
#undef LIST_OPT
#define CASE_OPT(name, field)                                                  \
  if (key == name) { return parseCase(style.field); }
  CASE_OPT("KeywordCase", keywordCase)
  CASE_OPT("FunctionCase", functionCase)
  CASE_OPT("DataTypeCase", dataTypeCase)
  CASE_OPT("IdentifierCase", identifierCase)
#undef CASE_OPT
  if (key == "ClauseAlignment") {
    if (value == "Left") style.clauseAlignment = ClauseAlignment::Left;
    else if (value == "RiverRight") style.clauseAlignment = ClauseAlignment::RiverRight;
    else { errorOut = "invalid ClauseAlignment"; return false; }
    return true;
  }
  if (key == "ClauseBodyStyle") {
    if (value == "SameLine") style.clauseBodyStyle = ClauseBodyStyle::SameLine;
    else if (value == "NewLineIndented") style.clauseBodyStyle = ClauseBodyStyle::NewLineIndented;
    else { errorOut = "invalid ClauseBodyStyle"; return false; }
    return true;
  }
  if (key == "BooleanOperatorPosition") {
    if (value == "Leading") style.booleanOperatorPosition = BooleanOperatorPosition::Leading;
    else if (value == "Trailing") style.booleanOperatorPosition = BooleanOperatorPosition::Trailing;
    else { errorOut = "invalid BooleanOperatorPosition"; return false; }
    return true;
  }
  if (key == "CaseWhenIndent") {
    if (value == "Indented") style.caseWhenIndent = CaseWhenIndent::Indented;
    else if (value == "SameColumn") style.caseWhenIndent = CaseWhenIndent::SameColumn;
    else { errorOut = "invalid CaseWhenIndent"; return false; }
    return true;
  }
  if (key == "CaseThenStyle") {
    if (value == "Auto") style.caseThenStyle = CaseThenStyle::Auto;
    else if (value == "SameLine") style.caseThenStyle = CaseThenStyle::SameLine;
    else if (value == "NewLine") style.caseThenStyle = CaseThenStyle::NewLine;
    else if (value == "NewLineIndented") style.caseThenStyle = CaseThenStyle::NewLineIndented;
    else { errorOut = "invalid CaseThenStyle"; return false; }
    return true;
  }
  if (key == "CommaPosition") {
    if (value == "Trailing") style.commaPosition = CommaPosition::Trailing;
    else if (value == "Leading") style.commaPosition = CommaPosition::Leading;
    else { errorOut = "invalid CommaPosition"; return false; }
    return true;
  }
  if (key == "LineEnding") {
    if (value == "Preserve") style.lineEnding = LineEnding::Preserve;
    else if (value == "LF") style.lineEnding = LineEnding::LF;
    else if (value == "CRLF") style.lineEnding = LineEnding::CRLF;
    else { errorOut = "invalid LineEnding"; return false; }
    return true;
  }
  errorOut = "unknown SQL format option: " + key;
  return false;
}

std::string serializeKvEntries(const std::vector<std::pair<std::string, MiniJson::Value>> &obj) {
  std::ostringstream out;
  for (const auto &[k, v] : obj) {
    if (v.type == MiniJson::Type::String || v.type == MiniJson::Type::Bool ||
        v.type == MiniJson::Type::Number) {
      out << k << ": " << v.s << '\n';
    }
  }
  return out.str();
}

std::string decodeFileUri(std::string_view uri) {
  constexpr std::string_view prefix = "file://";
  if (uri.size() < prefix.size() || uri.substr(0, prefix.size()) != prefix)
    return std::string(uri);
  std::string_view rest = uri.substr(prefix.size());
  if (rest.size() >= 9 && rest.substr(0, 9) == "localhost") {
    rest = rest.substr(9);
  }
  std::string out;
  out.reserve(rest.size());
  auto hexVal = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < rest.size(); ++i) {
    if (rest[i] == '%' && i + 2 < rest.size()) {
      const int hi = hexVal(rest[i + 1]);
      const int lo = hexVal(rest[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(rest[i]);
  }
  return out;
}

#ifdef QUESAIL_SQL_NO_STD_FILESYSTEM
std::wstring fsUtf8ToWide(std::string_view utf8) {
  if (utf8.empty()) return {};
  const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                         nullptr, 0);
  if (needed <= 0) return {};
  std::wstring wide(static_cast<std::size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &wide[0], needed);
  return wide;
}

bool fsIsRegularFile(std::string_view path) {
  const std::wstring wp = fsUtf8ToWide(path);
  if (wp.empty()) return false;
  const DWORD attrs = GetFileAttributesW(wp.c_str());
  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool fsIsDirectory(std::string_view path) {
  const std::wstring wp = fsUtf8ToWide(path);
  if (wp.empty()) return false;
  const DWORD attrs = GetFileAttributesW(wp.c_str());
  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool fsExists(std::string_view path) {
  const std::wstring wp = fsUtf8ToWide(path);
  if (wp.empty()) return false;
  return GetFileAttributesW(wp.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::optional<std::uintmax_t> fsFileSize(std::string_view path) {
  const std::wstring wp = fsUtf8ToWide(path);
  if (wp.empty()) return std::nullopt;
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!GetFileAttributesExW(wp.c_str(), GetFileExInfoStandard, &data)) return std::nullopt;
  if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return std::nullopt;
  return (static_cast<std::uintmax_t>(data.nFileSizeHigh) << 32) |
         static_cast<std::uintmax_t>(data.nFileSizeLow);
}

std::string fsParentPath(std::string_view path) {
  std::size_t end = path.size();
  while (end > 0 && (path[end - 1] == '/' || path[end - 1] == '\\')) {
    if (end == 1 || (end == 3 && path[1] == ':')) break;
    --end;
  }
  const std::string_view trimmed = path.substr(0, end);
  const std::size_t sep = trimmed.find_last_of("/\\");
  if (sep == std::string_view::npos) return {};
  if (sep == 0) return std::string(trimmed.substr(0, 1));
  if (sep == 2 && trimmed[1] == ':') return std::string(trimmed.substr(0, 3));
  return std::string(trimmed.substr(0, sep));
}

std::string fsFilename(std::string_view path) {
  const std::size_t sep = path.find_last_of("/\\");
  return std::string(sep == std::string_view::npos ? path : path.substr(sep + 1));
}

std::string fsJoinPath(std::string_view dir, std::string_view name) {
  if (dir.empty()) return std::string(name);
  std::string out(dir);
  if (out.back() != '/' && out.back() != '\\') out.push_back('\\');
  out.append(name);
  return out;
}
#else
bool fsIsRegularFile(std::string_view path) {
  std::error_code ec;
  return std::filesystem::is_regular_file(std::filesystem::path(path), ec) && !ec;
}

bool fsIsDirectory(std::string_view path) {
  std::error_code ec;
  return std::filesystem::is_directory(std::filesystem::path(path), ec) && !ec;
}

bool fsExists(std::string_view path) {
  std::error_code ec;
  return std::filesystem::exists(std::filesystem::path(path), ec) && !ec;
}

std::optional<std::uintmax_t> fsFileSize(std::string_view path) {
  std::error_code ec;
  const auto sz = std::filesystem::file_size(std::filesystem::path(path), ec);
  if (ec) return std::nullopt;
  return sz;
}

std::string fsParentPath(std::string_view path) {
  return std::filesystem::path(path).parent_path().string();
}

std::string fsFilename(std::string_view path) {
  return std::filesystem::path(path).filename().string();
}

std::string fsJoinPath(std::string_view dir, std::string_view name) {
  return (std::filesystem::path(dir) / name).string();
}
#endif

std::optional<std::string> readBoundedFile(const std::string &path) {
  if (!fsIsRegularFile(path))
    return std::nullopt;
  const auto sz = fsFileSize(path);
  if (!sz || *sz > 65536)
    return std::nullopt;
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return std::nullopt;
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

} // namespace

const std::vector<FormatOptionDescriptor> &formatStyleSchema() {
  static const std::vector<FormatOptionEnumValue> kListVals = {
      {"Inline", "同一行"},
      {"Fit", "按行宽换行"},
      {"Vertical", "每项一行"},
  };
  static const std::vector<FormatOptionEnumValue> kCaseVals = {
      {"Preserve", "保留原样"},
      {"Upper", "大写"},
      {"Lower", "小写"},
      {"Capitalize", "首字母大写"},
  };
  static const std::vector<FormatOptionDescriptor> schema = {
      // Basic
      {"IndentWidth", "缩进宽度", "", FormatOptionType::UInt, FormatOptionCategory::Basic, 1, 8, {}},
      {"ContinuationIndentWidth", "续行缩进", "", FormatOptionType::UInt, FormatOptionCategory::Basic, 0, 16, {}},
      {"TabWidth", "Tab 宽度", "", FormatOptionType::UInt, FormatOptionCategory::Basic, 1, 8, {}},
      {"ColumnLimit", "每行最长字符（0 为不限）",
       "在 SQL 允许换行的位置限制行宽。长字符串、标识符和其他不可拆开的内容可能超过限制。",
       FormatOptionType::UInt, FormatOptionCategory::Basic, 0, 240, {}},
      {"ShortStatementSingleLineLimit", "短语句单行阈值（0 为关闭）",
       "当语句不含注释且长度不超过此阈值时，保持为单行显示。",
       FormatOptionType::UInt, FormatOptionCategory::Basic, 0, 240, {}},
      {"UseTabs", "使用 Tab 缩进", "", FormatOptionType::Bool, FormatOptionCategory::Basic, 0, 0, {}},
      {"KeywordCase", "关键字大小写", "", FormatOptionType::Enum, FormatOptionCategory::Basic, 0, 0, kCaseVals},
      {"FunctionCase", "函数名大小写", "", FormatOptionType::Enum, FormatOptionCategory::Basic, 0, 0, kCaseVals},
      {"DataTypeCase", "数据类型大小写", "", FormatOptionType::Enum, FormatOptionCategory::Basic, 0, 0, kCaseVals},
      {"IdentifierCase", "标识符大小写", "仅作用于未加引号的标识符，引号标识符始终保持原样。",
       FormatOptionType::Enum, FormatOptionCategory::Basic, 0, 0, kCaseVals},
      {"LineEnding", "换行符", "", FormatOptionType::Enum, FormatOptionCategory::Basic, 0, 0,
       {{"Preserve", "保留原样"}, {"LF", "LF"}, {"CRLF", "CRLF"}}},
      {"FinalNewline", "文件末尾换行", "", FormatOptionType::Bool, FormatOptionCategory::Basic, 0, 0, {}},
      {"BlankLinesBetweenStatements", "语句间空行", "", FormatOptionType::UInt, FormatOptionCategory::Basic, 0, 3, {}},
      {"MaxEmptyLines", "保留空行上限", "", FormatOptionType::UInt, FormatOptionCategory::Basic, 0, 3, {}},
      {"RespectFormatDirectives", "尊重局部免格式化注释", "跳过 -- quesail-fmt: off 与 on 之间的语句。",
       FormatOptionType::Bool, FormatOptionCategory::Basic, 0, 0, {}},

      // Lists
      {"SelectList", "SELECT 字段", "", FormatOptionType::Enum, FormatOptionCategory::Lists, 0, 0, kListVals},
      {"InsertColumns", "INSERT 字段", "", FormatOptionType::Enum, FormatOptionCategory::Lists, 0, 0, kListVals},
      {"ValuesRows", "VALUES 行", "", FormatOptionType::Enum, FormatOptionCategory::Lists, 0, 0, kListVals},
      {"UpdateAssignments", "UPDATE 赋值", "", FormatOptionType::Enum, FormatOptionCategory::Lists, 0, 0, kListVals},
      {"DdlColumns", "DDL 字段", "", FormatOptionType::Enum, FormatOptionCategory::Lists, 0, 0, kListVals},
      {"DdlOptions", "DDL 对象选项", "", FormatOptionType::Enum, FormatOptionCategory::Lists, 0, 0, kListVals},
      {"FunctionArguments", "函数调用参数", "", FormatOptionType::Enum, FormatOptionCategory::Lists, 0, 0, kListVals},
      {"InListItemsPerLine", "IN 列表每行项数（0 为不限）", "控制 IN (...) 中每行最多放置的值数量。",
       FormatOptionType::UInt, FormatOptionCategory::Lists, 0, 20, {}},
      {"CommaPosition", "逗号位置", "", FormatOptionType::Enum, FormatOptionCategory::Lists, 0, 0,
       {{"Trailing", "行末"}, {"Leading", "行首"}}},

      // Wrapping & Alignment
      {"ClauseAlignment", "主子句对齐方式", "选择标准左对齐或经典河流右对齐。",
       FormatOptionType::Enum, FormatOptionCategory::WrappingAndAlignment, 0, 0,
       {{"Left", "左对齐"}, {"RiverRight", "河流右对齐"}}},
      {"RiverWidth", "河流对齐列宽（0 为自动）", "", FormatOptionType::UInt, FormatOptionCategory::WrappingAndAlignment, 0, 24, {}},
      {"ClauseBodyStyle", "子句体位置", "控制 SELECT/FROM/WHERE 后的内容保持同行还是换行缩进。",
       FormatOptionType::Enum, FormatOptionCategory::WrappingAndAlignment, 0, 0,
       {{"SameLine", "与子句同行"}, {"NewLineIndented", "子句后换行缩进"}}},
      {"BreakBeforeClauses", "子句另起一行", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"BreakBeforeJoin", "JOIN 另起一行", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"IndentJoin", "缩进 JOIN 子句", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"BreakBeforeJoinOn", "JOIN 的 ON 另起一行", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"BreakBeforeBooleanOperators", "AND / OR 另起一行", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"BooleanOperatorPosition", "AND / OR 位置", "", FormatOptionType::Enum, FormatOptionCategory::WrappingAndAlignment, 0, 0,
       {{"Leading", "行首"}, {"Trailing", "行末"}}},
      {"BreakBeforeSetOperator", "集合运算另起一行", "控制 UNION / INTERSECT / EXCEPT 前是否换行。",
       FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"BlankLinesAroundSetOperator", "集合运算前后空行", "", FormatOptionType::UInt, FormatOptionCategory::WrappingAndAlignment, 0, 2, {}},
      {"BreakBeforeSemicolon", "分号单独换行", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"IndentSubqueries", "缩进子查询", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"IndentCaseBranches", "缩进 CASE 分支", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"CaseWhenIndent", "CASE WHEN 缩进", "控制多行 CASE 中 WHEN / ELSE 相对 CASE 是缩进一级还是与 CASE 同列对齐。",
       FormatOptionType::Enum, FormatOptionCategory::WrappingAndAlignment, 0, 0,
       {{"Indented", "相对 CASE 缩进"}, {"SameColumn", "与 CASE 同列"}}},
      {"CaseThenStyle", "CASE THEN 换行", "控制 CASE WHEN 中 THEN 与 WHEN 同行、仅嵌套 CASE 时换行，还是始终换行。",
       FormatOptionType::Enum, FormatOptionCategory::WrappingAndAlignment, 0, 0,
       {{"Auto", "嵌套 CASE 时换行"}, {"SameLine", "与 WHEN 同行"}, {"NewLine", "另起一行（与 WHEN 同列）"}, {"NewLineIndented", "另起一行并缩进"}}},
      {"SpacesAroundOperators", "运算符两侧空格", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"SpaceAfterComma", "逗号后空格", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"SpacesInParentheses", "括号内空格", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"SpaceBeforeFunctionParen", "函数名与左括号间空格", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"BreakAfterOpeningParen", "多行左括号后换行", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"BreakBeforeClosingParen", "多行右括号前换行", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"AlignAliases", "对齐 SELECT 别名", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"AlignDdlColumns", "对齐 DDL 列定义", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"AlignCaseWhen", "对齐 CASE WHEN 的 THEN", "将同一 CASE 表达式中多行 WHEN 分支的 THEN 垂直对齐。",
       FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"BreakWindowClauses", "窗口函数 OVER 分行", "将 OVER (PARTITION BY ... ORDER BY ... ROWS ...) 拆分为多行缩进。",
       FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"BreakBooleanGroups", "括号内布尔条件分组换行", "在括号内嵌套的 AND / OR 条件分组处按层级换行缩进。",
       FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"AlignTrailingComments", "对齐行尾注释", "", FormatOptionType::Bool, FormatOptionCategory::WrappingAndAlignment, 0, 0, {}},
      {"AssignmentAlignment", "等号与赋值对齐", "", FormatOptionType::Enum, FormatOptionCategory::WrappingAndAlignment, 0, 0,
       {{"None", "不补齐空格"}, {"Equals", "对齐等号"}, {"EqualsAndValues", "对齐等号，值右对齐"}}},

      // Routines
      {"RoutineParameters", "函数 / 过程参数", "", FormatOptionType::Enum, FormatOptionCategory::Routines, 0, 0, kListVals},
      {"RoutineMaxEmptyLines", "函数 / 过程 / 触发器内保留空行上限",
       "控制函数、存储过程、触发器与包体内部最多保留的连续空行数（默认 0，去除多余空行）。",
       FormatOptionType::UInt, FormatOptionCategory::Routines, 0, 3, {}},
      {"AlignDeclareVariables", "对齐 DECLARE 变量声明", "对齐过程体 DECLARE 段中变量名、类型与初始值。",
       FormatOptionType::Bool, FormatOptionCategory::Routines, 0, 0, {}},
      {"FormatRoutineBodies", "格式化已识别的 PostgreSQL 美元引号函数体", "", FormatOptionType::Bool, FormatOptionCategory::Routines, 0, 0, {}},
  };
  return schema;
}

FormatStyleParseResult parseFormatStyleConfig(std::string_view config,
                                              FormatStyle style,
                                              bool strict) {
  FormatStyleParseResult result;
  result.style = style;
  if (config.size() > 65536) {
    if (strict)
      throw std::invalid_argument("SQL format config exceeds 64 KiB");
    result.warnings.emplace_back("SQL format config exceeds 64 KiB");
    return result;
  }

  std::vector<std::pair<std::string, std::string>> entries;
  std::unordered_set<std::string> seen;
  const std::string trimmedAll = trim(config);

  if (!trimmedAll.empty() && trimmedAll.front() == '{') {
    MiniJson parser(trimmedAll);
    MiniJson::Value root;
    std::string err;
    if (!parser.parseObject(root, err)) {
      if (strict) throw std::invalid_argument(err);
      result.warnings.push_back(err);
      return result;
    }
    for (const auto &[rawKey, val] : root.obj) {
      if (toLowerAscii(rawKey) == "dialects" && val.type == MiniJson::Type::Object) {
        for (const auto &[dName, dVal] : val.obj) {
          if (dVal.type == MiniJson::Type::Object) {
            result.dialectOverrides[toLowerAscii(dName)] = serializeKvEntries(dVal.obj);
          }
        }
        continue;
      }
      if (val.type != MiniJson::Type::String && val.type != MiniJson::Type::Bool &&
          val.type != MiniJson::Type::Number) {
        if (strict) throw std::invalid_argument("invalid value type for " + rawKey);
        result.warnings.push_back("invalid value type for " + rawKey);
        continue;
      }
      const std::string key = canonicalOptionKey(rawKey);
      if (!seen.insert(key).second) {
        if (strict) throw std::invalid_argument("duplicate SQL format option: " + key);
        result.warnings.push_back("duplicate SQL format option: " + key);
        continue;
      }
      entries.emplace_back(key, val.s);
    }
  } else {
    std::istringstream input{std::string(config)};
    std::string currentDialectSection;
    for (std::string line; std::getline(input, line);) {
      auto text = trim(line);
      if (text.empty() || text[0] == '#' || text == "---" || text == "...")
        continue;
      if (text.front() == '[' && text.back() == ']') {
        const std::string section = toLowerAscii(trim(text.substr(1, text.size() - 2)));
        constexpr std::string_view kPrefix = "dialect.";
        if (section.size() > kPrefix.size() && section.substr(0, kPrefix.size()) == kPrefix) {
          currentDialectSection = section.substr(kPrefix.size());
        } else {
          currentDialectSection.clear();
          if (strict)
            throw std::invalid_argument("unknown SQL format section: " + section);
          result.warnings.push_back("unknown SQL format section: " + section);
        }
        continue;
      }
      if (!currentDialectSection.empty()) {
        result.dialectOverrides[currentDialectSection] += text + "\n";
        continue;
      }
      const auto colon = text.find(':');
      if (colon == std::string::npos) {
        if (strict)
          throw std::invalid_argument("expected Key: Value in SQL format config");
        result.warnings.push_back("expected Key: Value in SQL format config");
        continue;
      }
      auto key = trim(text.substr(0, colon));
      auto value = trim(text.substr(colon + 1));
      if (const auto hash = value.find(" #"); hash != std::string::npos)
        value = trim(value.substr(0, hash));
      if (!seen.insert(key).second) {
        if (strict)
          throw std::invalid_argument("duplicate SQL format option: " + key);
        result.warnings.push_back("duplicate SQL format option: " + key);
        continue;
      }
      entries.emplace_back(std::move(key), std::move(value));
    }
  }

  for (const auto &entry : entries) {
    if (entry.first == "BasedOnStyle") {
      try {
        result.style = formatPreset(entry.second);
      } catch (const std::exception &ex) {
        if (strict) throw;
        result.warnings.emplace_back(ex.what());
      }
    }
  }

  for (const auto &[key, value] : entries) {
    std::string err;
    if (!applySingleOption(key, value, seen, result.style, err)) {
      if (strict) throw std::invalid_argument(err);
      result.warnings.push_back(std::move(err));
    }
  }

  if (result.style.columnLimit != 0 && result.style.columnLimit < 40) {
    if (strict) throw std::invalid_argument("ColumnLimit must be 0 or 40..240");
    result.warnings.emplace_back("ColumnLimit must be 0 or 40..240");
    result.style.columnLimit = 40;
  }
  if (result.style.shortStatementSingleLineLimit != 0 &&
      result.style.shortStatementSingleLineLimit < 20) {
    if (strict)
      throw std::invalid_argument("ShortStatementSingleLineLimit must be 0 or 20..240");
    result.warnings.emplace_back("ShortStatementSingleLineLimit must be 0 or 20..240");
    result.style.shortStatementSingleLineLimit = 20;
  }
  return result;
}

std::string dumpFormatStyleJson(const FormatStyle &style) {
  std::istringstream in(dumpFormatStyle(style));
  std::ostringstream out;
  out << "{\n";
  bool first = true;
  for (std::string line; std::getline(in, line);) {
    auto text = trim(line);
    if (text.empty() || text[0] == '#')
      continue;
    const auto colon = text.find(':');
    if (colon == std::string::npos)
      continue;
    const std::string key = trim(text.substr(0, colon));
    const std::string val = trim(text.substr(colon + 1));
    if (!first) out << ",\n";
    first = false;
    out << "  \"" << escapeJson(key) << "\": ";
    const bool isBool = (val == "true" || val == "false");
    const bool isNum = !val.empty() && val.find_first_not_of("0123456789") == std::string::npos;
    if (isBool || isNum) {
      out << val;
    } else {
      out << "\"" << escapeJson(val) << "\"";
    }
  }
  out << "\n}\n";
  return out.str();
}

std::optional<std::string> findProjectFormatConfig(std::string_view scriptOrDirPath) {
  if (scriptOrDirPath.empty())
    return std::nullopt;
  std::string dir = fsIsDirectory(scriptOrDirPath) ? std::string(scriptOrDirPath)
                                                   : fsParentPath(scriptOrDirPath);
  if (dir.empty())
    return std::nullopt;
  for (int level = 0; level < 32; ++level) {
    const std::string plain = fsJoinPath(dir, ".quesail-format");
    if (fsIsRegularFile(plain)) {
      if (const auto sz = fsFileSize(plain); sz && *sz <= 65536)
        return plain;
    }
    const std::string json = fsJoinPath(dir, ".quesail-format.json");
    if (fsIsRegularFile(json)) {
      if (const auto sz = fsFileSize(json); sz && *sz <= 65536)
        return json;
    }
    if (fsExists(fsJoinPath(dir, ".git"))) {
      break;
    }
    const std::string parent = fsParentPath(dir);
    if (parent.empty() || parent == dir)
      break;
    dir = parent;
  }
  return std::nullopt;
}

namespace {
bool matchesEditorConfigSection(std::string_view section, std::string_view fileName) {
  const std::string sec = toLowerAscii(trim(section));
  const std::string fn = toLowerAscii(fileName);
  if (sec == "*" || sec == "*.*") return true;
  if (sec == "*.sql") return fn.size() > 4 && fn.substr(fn.size() - 4) == ".sql";
  if (sec.size() > 4 && sec.substr(0, 3) == "*.{" && sec.back() == '}') {
    std::string_view inner(sec.data() + 3, sec.size() - 4);
    std::size_t s = 0;
    while (s <= inner.size()) {
      const std::size_t comma = inner.find(',', s);
      const std::string_view ext =
          comma == std::string_view::npos ? inner.substr(s) : inner.substr(s, comma - s);
      const std::string suffix = "." + trim(ext);
      if (suffix.size() > 1 && fn.size() > suffix.size() &&
          fn.substr(fn.size() - suffix.size()) == suffix)
        return true;
      if (comma == std::string_view::npos) break;
      s = comma + 1;
    }
  }
  return sec == fn;
}

void applyEditorConfigForPath(std::string_view scriptPath, FormatStyle &style) {
  if (scriptPath.empty()) return;
  const std::string rawName = fsFilename(scriptPath);
  const std::string fileName = rawName.empty() ? "query.sql" : rawName;
  std::string dir = fsIsDirectory(scriptPath) ? std::string(scriptPath) : fsParentPath(scriptPath);
  if (dir.empty()) return;
  std::vector<std::string> contents;
  for (int level = 0; level < 32; ++level) {
    const std::string ecPath = fsJoinPath(dir, ".editorconfig");
    if (fsIsRegularFile(ecPath)) {
      if (const auto txt = readBoundedFile(ecPath)) {
        contents.push_back(*txt);
        std::istringstream check(*txt);
        bool isRoot = false;
        for (std::string line; std::getline(check, line);) {
          const auto t = toLowerAscii(trim(line));
          if (!t.empty() && t.front() == '[') break;
          if (t.rfind("root", 0) == 0) {
            const auto eq = t.find('=');
            if (eq != std::string::npos && trim(t.substr(eq + 1)) == "true") {
              isRoot = true;
              break;
            }
          }
        }
        if (isRoot) break;
      }
    }
    if (fsExists(fsJoinPath(dir, ".git"))) break;
    const std::string parent = fsParentPath(dir);
    if (parent.empty() || parent == dir) break;
    dir = parent;
  }
  // Apply outermost to innermost so closer .editorconfig overrides parent.
  for (auto it = contents.rbegin(); it != contents.rend(); ++it) {
    std::istringstream in(*it);
    bool active = false;
    bool sawIndentSize = false;
    bool sawContIndent = false;
    for (std::string line; std::getline(in, line);) {
      const auto t = trim(line);
      if (t.empty() || t[0] == '#' || t[0] == ';') continue;
      if (t.front() == '[' && t.back() == ']') {
        active = matchesEditorConfigSection(t.substr(1, t.size() - 2), fileName);
        continue;
      }
      if (!active) continue;
      const auto eq = t.find('=');
      if (eq == std::string::npos) continue;
      const std::string k = toLowerAscii(trim(t.substr(0, eq)));
      const std::string v = toLowerAscii(trim(t.substr(eq + 1)));
      if (k == "indent_style") {
        if (v == "tab") style.useTabs = true;
        else if (v == "space") style.useTabs = false;
      } else if (k == "indent_size" && !v.empty() && v.find_first_not_of("0123456789") == std::string::npos) {
        if (const auto parsed = compiler::parseStrictUlong(v)) {
          style.indentWidth = static_cast<unsigned>(std::clamp(*parsed, 1ul, 8ul));
          sawIndentSize = true;
        }
      } else if (k == "tab_width" && !v.empty() && v.find_first_not_of("0123456789") == std::string::npos) {
        if (const auto parsed = compiler::parseStrictUlong(v))
          style.tabWidth = static_cast<unsigned>(std::clamp(*parsed, 1ul, 8ul));
      } else if (k == "continuation_indent_size" && !v.empty() && v.find_first_not_of("0123456789") == std::string::npos) {
        if (const auto parsed = compiler::parseStrictUlong(v)) {
          style.continuationIndentWidth = static_cast<unsigned>(std::clamp(*parsed, 0ul, 16ul));
          sawContIndent = true;
        }
      } else if (k == "end_of_line") {
        if (v == "lf") style.lineEnding = LineEnding::LF;
        else if (v == "crlf") style.lineEnding = LineEnding::CRLF;
      } else if (k == "insert_final_newline") {
        if (v == "true") style.finalNewline = true;
        else if (v == "false") style.finalNewline = false;
      } else if (k == "max_line_length") {
        if (v == "off") style.columnLimit = 0;
        else if (const auto parsed = compiler::parseStrictUlong(v))
          style.columnLimit = static_cast<unsigned>(std::clamp(*parsed, 40ul, 240ul));
      }
    }
    if (sawIndentSize && !sawContIndent) {
      style.continuationIndentWidth = style.indentWidth;
    }
  }
}
} // namespace

FormatStyle resolveFormatStyle(Dialect dialect,
                               const LayeredFormatConfig &cfg,
                               std::string_view scriptPath,
                               std::vector<std::string> *warningsOut) {
  FormatStyle effective = cfg.base;
  const std::string dKey = toLowerAscii(dialectName(dialect));

  // Layer 2: per-dialect override configured by user
  auto findOverride = [&](const std::map<std::string, std::string> &m) -> std::string {
    for (const auto &[k, v] : m) {
      if (toLowerAscii(k) == dKey)
        return v;
    }
    return {};
  };
  const std::string userDialectCfg = findOverride(cfg.dialectOverrideConfigs);
  if (!userDialectCfg.empty()) {
    auto parsed = parseFormatStyleConfig(userDialectCfg, effective, /*strict=*/false);
    effective = parsed.style;
    if (warningsOut) {
      warningsOut->insert(warningsOut->end(), parsed.warnings.begin(), parsed.warnings.end());
    }
  }

  // Layer 3a: .editorconfig fallback (outermost to innermost)
  if (cfg.discoverProjectFile && !scriptPath.empty()) {
    applyEditorConfigForPath(scriptPath, effective);
  }

  // Layer 3b: project-level .quesail-format / .quesail-format.json (overrides .editorconfig)
  if (cfg.discoverProjectFile && !scriptPath.empty()) {
    if (const auto cfgPath = findProjectFormatConfig(scriptPath)) {
      if (const auto content = readBoundedFile(*cfgPath)) {
        auto parsed = parseFormatStyleConfig(*content, effective, /*strict=*/false);
        effective = parsed.style;
        if (warningsOut) {
          warningsOut->insert(warningsOut->end(), parsed.warnings.begin(), parsed.warnings.end());
        }
        const std::string projDialectCfg = findOverride(parsed.dialectOverrides);
        if (!projDialectCfg.empty()) {
          auto dParsed = parseFormatStyleConfig(projDialectCfg, effective, /*strict=*/false);
          effective = dParsed.style;
          if (warningsOut) {
            warningsOut->insert(warningsOut->end(), dParsed.warnings.begin(), dParsed.warnings.end());
          }
        }
      }
    }
  }

  return effective;
}

std::string formatSqlAsCodeString(std::string_view sql, CodeStringStyle style) {
  std::string norm;
  norm.reserve(sql.size());
  for (std::size_t i = 0; i < sql.size(); ++i) {
    if (sql[i] == '\r') {
      if (i + 1 < sql.size() && sql[i + 1] == '\n') ++i;
      norm.push_back('\n');
    } else {
      norm.push_back(sql[i]);
    }
  }
  while (!norm.empty() && norm.back() == '\n') norm.pop_back();
  if (style == CodeStringStyle::TripleQuoteBlock) {
    std::string body;
    body.reserve(norm.size() + 8);
    for (std::size_t i = 0; i < norm.size(); ++i) {
      if (i + 2 < norm.size() && norm[i] == '"' && norm[i + 1] == '"' && norm[i + 2] == '"') {
        body += "\\\"\\\"\\\"";
        i += 2;
      } else {
        body.push_back(norm[i]);
      }
    }
    return "\"\"\"\n" + body + "\n\"\"\"";
  }
  if (style == CodeStringStyle::BacktickTemplate) {
    std::string body;
    body.reserve(norm.size() + 8);
    for (std::size_t i = 0; i < norm.size(); ++i) {
      if (norm[i] == '`' || norm[i] == '\\') {
        body.push_back('\\');
        body.push_back(norm[i]);
      } else if (norm[i] == '$' && i + 1 < norm.size() && norm[i + 1] == '{') {
        body += "\\${";
        ++i;
      } else {
        body.push_back(norm[i]);
      }
    }
    return "`" + body + "`";
  }
  // QuotedConcat
  std::vector<std::string_view> lines;
  std::size_t start = 0;
  while (start <= norm.size()) {
    const std::size_t nl = norm.find('\n', start);
    if (nl == std::string::npos) {
      lines.emplace_back(norm.data() + start, norm.size() - start);
      break;
    }
    lines.emplace_back(norm.data() + start, nl - start);
    start = nl + 1;
  }
  std::string out;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    out.push_back('"');
    for (char c : lines[i]) {
      if (c == '\\' || c == '"') out.push_back('\\');
      out.push_back(c);
    }
    if (i + 1 < lines.size()) {
      out += "\\n\" +\n";
    } else {
      out.push_back('"');
    }
  }
  return out;
}

FormatStyle resolveFormatStyleForUri(Dialect dialect,
                                     const FormatStyle &base,
                                     std::string_view fileUri) {
  LayeredFormatConfig cfg;
  cfg.base = base;
  cfg.discoverProjectFile = true;
  return resolveFormatStyle(dialect, cfg, decodeFileUri(fileUri));
}

} // namespace quesail::sql::compiler
