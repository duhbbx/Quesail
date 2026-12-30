#include "quesail/sql/lsp/server.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/optimizer/lint_cst_rules.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/compiler/signature_help.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>

namespace quesail::sql::lsp {
namespace detail {
void cancelLspDocumentEpoch(optimizer::SqlQueryGraph &, const std::string &);
cst::BlockCstReuseStats applyLspIncrementalEdit(optimizer::SqlQueryGraph &, const std::string &, compiler::Dialect, const compiler::LanguageOptions &, std::string_view, std::size_t, std::size_t, std::string_view);
cst::BlockCstReuseStats applyLspFullTextEdit(optimizer::SqlQueryGraph &, const std::string &, compiler::Dialect, const compiler::LanguageOptions &, std::string_view, std::string_view);
void removeLspDocumentFromGraph(optimizer::SqlQueryGraph &, const std::string &);
std::shared_ptr<compiler::Compilation> ensureLspDocumentCompilation(const optimizer::SqlQueryGraph &, const std::string &, compiler::Dialect, const std::string &, const compiler::LanguageOptions &, const compiler::CatalogSnapshot *, const compiler::NameResolutionContext &);
compiler::SqlOutline resolveLspDocumentOutline(optimizer::SqlQueryGraph &, const std::string &, compiler::Dialect, const std::string &, const compiler::LanguageOptions &); compiler::LanguageOptions withLspUnreferencedLimit(compiler::LanguageOptions); bool isLspUnnecessaryDiagnostic(const compiler::Diagnostic &);
} // namespace detail
std::vector<std::string> buildRefactoringCodeActionJsons(const std::string &, compiler::Dialect, const std::string &, const compiler::Compilation &, compiler::SourceRange, const compiler::LanguageOptions &, const compiler::CatalogSnapshot *, const compiler::SqlWorkspaceStubIndex *, const compiler::NameResolutionContext &);
std::string buildExecuteRefactoringCommandJson(std::string_view, std::string_view, const std::string &, compiler::Dialect, const std::string &, const compiler::LanguageOptions &, const compiler::CatalogSnapshot *, const compiler::SqlWorkspaceStubIndex *, const compiler::NameResolutionContext &);
namespace {

// Minimal zero-dependency C++17 JSON DOM for LSP JSON-RPC and SARIF output.
struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::vector<std::pair<std::string, JsonValue>>;

struct JsonValue {
  using Storage = std::variant<std::nullptr_t, bool, double, std::string,
                               JsonArray, JsonObject>;
  Storage data = nullptr;

  JsonValue() = default;
  JsonValue(std::nullptr_t) : data(nullptr) {}
  JsonValue(bool b) : data(b) {}
  JsonValue(int n) : data(static_cast<double>(n)) {}
  JsonValue(std::size_t n) : data(static_cast<double>(n)) {}
  JsonValue(double d) : data(d) {}
  JsonValue(const char *s) : data(std::string(s ? s : "")) {}
  JsonValue(std::string s) : data(std::move(s)) {}
  JsonValue(std::string_view s) : data(std::string(s)) {}
  JsonValue(JsonArray a) : data(std::move(a)) {}
  JsonValue(JsonObject o) : data(std::move(o)) {}

  static JsonValue array() { return JsonValue(JsonArray{}); }
  static JsonValue object() { return JsonValue(JsonObject{}); }

  bool isNull() const { return std::holds_alternative<std::nullptr_t>(data); }
  bool isBool() const { return std::holds_alternative<bool>(data); }
  bool isNumber() const { return std::holds_alternative<double>(data); }
  bool isString() const { return std::holds_alternative<std::string>(data); }
  bool isArray() const { return std::holds_alternative<JsonArray>(data); }
  bool isObject() const { return std::holds_alternative<JsonObject>(data); }

  const std::string *asString() const {
    return std::get_if<std::string>(&data);
  }
  const JsonArray *asArray() const { return std::get_if<JsonArray>(&data); }
  const JsonObject *asObject() const { return std::get_if<JsonObject>(&data); }
  std::optional<double> asDouble() const {
    if (const auto *d = std::get_if<double>(&data))
      return *d;
    return std::nullopt;
  }
  std::optional<long long> asInt() const {
    if (const auto *d = std::get_if<double>(&data))
      return static_cast<long long>(*d);
    return std::nullopt;
  }

  const JsonValue *find(std::string_view key) const {
    const auto *obj = asObject();
    if (!obj)
      return nullptr;
    for (const auto &kv : *obj) {
      if (kv.first == key)
        return &kv.second;
    }
    return nullptr;
  }

  std::string getString(std::string_view key,
                        std::string_view fallback = "") const {
    if (const auto *v = find(key)) {
      if (const auto *s = v->asString())
        return *s;
    }
    return std::string(fallback);
  }

  std::optional<long long> getInt(std::string_view key) const {
    if (const auto *v = find(key))
      return v->asInt();
    return std::nullopt;
  }

  JsonObject &mutObject() { return std::get<JsonObject>(data); }
  JsonArray &mutArray() { return std::get<JsonArray>(data); }

  void set(std::string key, JsonValue val) {
    auto &obj = mutObject();
    for (auto &kv : obj) {
      if (kv.first == key) {
        kv.second = std::move(val);
        return;
      }
    }
    obj.emplace_back(std::move(key), std::move(val));
  }

  void push(JsonValue val) { mutArray().push_back(std::move(val)); }
};

void appendUtf8Codepoint(std::uint32_t cp, std::string &out) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

class JsonParser {
public:
  explicit JsonParser(std::string_view input) : in_(input) {}

  std::optional<JsonValue> parseRoot() {
    skipWs();
    auto v = parseValue();
    if (!v)
      return std::nullopt;
    skipWs();
    if (pos_ != in_.size())
      return std::nullopt;
    return v;
  }

private:
  void skipWs() {
    while (pos_ < in_.size()) {
      const char ch = in_[pos_];
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
        ++pos_;
      else
        break;
    }
  }

  std::optional<JsonValue> parseValue() {
    skipWs();
    if (pos_ >= in_.size())
      return std::nullopt;
    const char ch = in_[pos_];
    if (ch == '"')
      return parseStringValue();
    if (ch == '{')
      return parseObject();
    if (ch == '[')
      return parseArray();
    if (ch == 't' && in_.substr(pos_, 4) == "true") {
      pos_ += 4;
      return JsonValue(true);
    }
    if (ch == 'f' && in_.substr(pos_, 5) == "false") {
      pos_ += 5;
      return JsonValue(false);
    }
    if (ch == 'n' && in_.substr(pos_, 4) == "null") {
      pos_ += 4;
      return JsonValue(nullptr);
    }
    if (ch == '-' || (ch >= '0' && ch <= '9'))
      return parseNumber();
    return std::nullopt;
  }

  std::optional<std::string> parseStringRaw() {
    if (pos_ >= in_.size() || in_[pos_] != '"')
      return std::nullopt;
    ++pos_;
    std::string out;
    while (pos_ < in_.size()) {
      const char ch = in_[pos_++];
      if (ch == '"')
        return out;
      if (ch == '\\') {
        if (pos_ >= in_.size())
          return std::nullopt;
        const char esc = in_[pos_++];
        switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          if (pos_ + 4 > in_.size())
            return std::nullopt;
          auto hex4 = [&](std::size_t off, std::uint32_t &v) -> bool {
            v = 0;
            for (std::size_t i = 0; i < 4; ++i) {
              const char h = in_[off + i];
              v <<= 4;
              if (h >= '0' && h <= '9')
                v |= static_cast<std::uint32_t>(h - '0');
              else if (h >= 'a' && h <= 'f')
                v |= static_cast<std::uint32_t>(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F')
                v |= static_cast<std::uint32_t>(h - 'A' + 10);
              else
                return false;
            }
            return true;
          };
          std::uint32_t cp = 0;
          if (!hex4(pos_, cp))
            return std::nullopt;
          pos_ += 4;
          if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 6 <= in_.size() &&
              in_[pos_] == '\\' && in_[pos_ + 1] == 'u') {
            std::uint32_t lo = 0;
            if (hex4(pos_ + 2, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
              pos_ += 6;
              cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
            }
          }
          appendUtf8Codepoint(cp, out);
          break;
        }
        default:
          return std::nullopt;
        }
      } else {
        out.push_back(ch);
      }
    }
    return std::nullopt;
  }

  std::optional<JsonValue> parseStringValue() {
    auto s = parseStringRaw();
    if (!s)
      return std::nullopt;
    return JsonValue(std::move(*s));
  }

  std::optional<JsonValue> parseNumber() {
    const std::size_t start = pos_;
    if (in_[pos_] == '-')
      ++pos_;
    if (pos_ >= in_.size() || !std::isdigit(static_cast<unsigned char>(in_[pos_])))
      return std::nullopt;
    while (pos_ < in_.size() &&
           std::isdigit(static_cast<unsigned char>(in_[pos_])))
      ++pos_;
    if (pos_ < in_.size() && in_[pos_] == '.') {
      ++pos_;
      if (pos_ >= in_.size() ||
          !std::isdigit(static_cast<unsigned char>(in_[pos_])))
        return std::nullopt;
      while (pos_ < in_.size() &&
             std::isdigit(static_cast<unsigned char>(in_[pos_])))
        ++pos_;
    }
    if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-'))
        ++pos_;
      if (pos_ >= in_.size() ||
          !std::isdigit(static_cast<unsigned char>(in_[pos_])))
        return std::nullopt;
      while (pos_ < in_.size() &&
             std::isdigit(static_cast<unsigned char>(in_[pos_])))
        ++pos_;
    }
    const auto parsed = compiler::parseStrictDouble(in_.substr(start, pos_ - start));
    if (!parsed) return std::nullopt;
    return JsonValue(*parsed);
  }

  std::optional<JsonValue> parseArray() {
    ++pos_;
    JsonArray arr;
    skipWs();
    if (pos_ < in_.size() && in_[pos_] == ']') {
      ++pos_;
      return JsonValue(std::move(arr));
    }
    while (pos_ < in_.size()) {
      auto item = parseValue();
      if (!item)
        return std::nullopt;
      arr.push_back(std::move(*item));
      skipWs();
      if (pos_ >= in_.size())
        return std::nullopt;
      if (in_[pos_] == ']') {
        ++pos_;
        return JsonValue(std::move(arr));
      }
      if (in_[pos_] != ',')
        return std::nullopt;
      ++pos_;
    }
    return std::nullopt;
  }

  std::optional<JsonValue> parseObject() {
    ++pos_;
    JsonObject obj;
    skipWs();
    if (pos_ < in_.size() && in_[pos_] == '}') {
      ++pos_;
      return JsonValue(std::move(obj));
    }
    while (pos_ < in_.size()) {
      skipWs();
      auto key = parseStringRaw();
      if (!key)
        return std::nullopt;
      skipWs();
      if (pos_ >= in_.size() || in_[pos_] != ':')
        return std::nullopt;
      ++pos_;
      auto val = parseValue();
      if (!val)
        return std::nullopt;
      obj.emplace_back(std::move(*key), std::move(*val));
      skipWs();
      if (pos_ >= in_.size())
        return std::nullopt;
      if (in_[pos_] == '}') {
        ++pos_;
        return JsonValue(std::move(obj));
      }
      if (in_[pos_] != ',')
        return std::nullopt;
      ++pos_;
    }
    return std::nullopt;
  }

  std::string_view in_;
  std::size_t pos_ = 0;
};

void writeJsonString(std::string_view s, std::string &out) {
  out.push_back('"');
  for (unsigned char ch : s) {
    switch (ch) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\b': out += "\\b"; break;
    case '\f': out += "\\f"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default:
      if (ch < 0x20) {
        static constexpr char kHex[] = "0123456789abcdef";
        out += "\\u00";
        out.push_back(kHex[(ch >> 4) & 0xF]);
        out.push_back(kHex[ch & 0xF]);
      } else {
        out.push_back(static_cast<char>(ch));
      }
      break;
    }
  }
  out.push_back('"');
}

void dumpJsonImpl(const JsonValue &v, std::string &out) {
  if (v.isNull()) {
    out += "null";
  } else if (v.isBool()) {
    out += std::get<bool>(v.data) ? "true" : "false";
  } else if (v.isNumber()) {
    const double d = std::get<double>(v.data);
    if (std::isfinite(d) && std::floor(d) == d &&
        d >= -9007199254740991.0 && d <= 9007199254740991.0) {
      out += std::to_string(static_cast<long long>(d));
    } else {
      std::ostringstream oss;
      oss << d;
      out += oss.str();
    }
  } else if (const auto *s = v.asString()) {
    writeJsonString(*s, out);
  } else if (const auto *arr = v.asArray()) {
    out.push_back('[');
    for (std::size_t i = 0; i < arr->size(); ++i) {
      if (i > 0)
        out.push_back(',');
      dumpJsonImpl((*arr)[i], out);
    }
    out.push_back(']');
  } else if (const auto *obj = v.asObject()) {
    out.push_back('{');
    for (std::size_t i = 0; i < obj->size(); ++i) {
      if (i > 0)
        out.push_back(',');
      writeJsonString((*obj)[i].first, out);
      out.push_back(':');
      dumpJsonImpl((*obj)[i].second, out);
    }
    out.push_back('}');
  }
}

std::string dumpJson(const JsonValue &v) {
  std::string out;
  out.reserve(256);
  dumpJsonImpl(v, out);
  return out;
}

// Convert between UTF-8 byte offsets and 0-based LSP (line, UTF-16 character).
struct LineIndex {
  std::vector<std::size_t> lineStarts{0};
  std::string_view text;

  explicit LineIndex(std::string_view src) : text(src) {
    for (std::size_t i = 0; i < src.size(); ++i) {
      if (src[i] == '\n')
        lineStarts.push_back(i + 1);
    }
  }

  std::pair<std::size_t, std::size_t> byteToLsp(std::size_t offset) const {
    const std::size_t clamped = std::min(offset, text.size());
    const auto it =
        std::upper_bound(lineStarts.begin(), lineStarts.end(), clamped);
    const std::size_t line =
        static_cast<std::size_t>(std::max<std::ptrdiff_t>(
            0, (it - lineStarts.begin()) - 1));
    const std::size_t start = lineStarts[line];
    std::size_t utf16Col = 0;
    std::size_t i = start;
    while (i < clamped) {
      const unsigned char b = static_cast<unsigned char>(text[i]);
      std::size_t step = 1;
      std::size_t units = 1;
      if ((b & 0x80) == 0) {
        step = 1;
        units = 1;
      } else if ((b & 0xE0) == 0xC0) {
        step = 2;
        units = 1;
      } else if ((b & 0xF0) == 0xE0) {
        step = 3;
        units = 1;
      } else if ((b & 0xF8) == 0xF0) {
        step = 4;
        units = 2;
      }
      if (i + step > clamped)
        break;
      i += step;
      utf16Col += units;
    }
    return {line, utf16Col};
  }

  std::size_t lspToByte(std::size_t line, std::size_t character) const {
    if (lineStarts.empty())
      return 0;
    if (line >= lineStarts.size())
      return text.size();
    const std::size_t lineStart = lineStarts[line];
    std::size_t lineEnd =
        (line + 1 < lineStarts.size()) ? lineStarts[line + 1] : text.size();
    while (lineEnd > lineStart &&
           (text[lineEnd - 1] == '\n' || text[lineEnd - 1] == '\r'))
      --lineEnd;

    std::size_t i = lineStart;
    std::size_t utf16 = 0;
    while (i < lineEnd && utf16 < character) {
      const unsigned char b = static_cast<unsigned char>(text[i]);
      std::size_t step = 1;
      std::size_t units = 1;
      if ((b & 0x80) == 0) {
        step = 1;
        units = 1;
      } else if ((b & 0xE0) == 0xC0) {
        step = 2;
        units = 1;
      } else if ((b & 0xF0) == 0xE0) {
        step = 3;
        units = 1;
      } else if ((b & 0xF8) == 0xF0) {
        step = 4;
        units = 2;
      }
      if (i + step > lineEnd)
        break;
      i += step;
      utf16 += units;
    }
    return i;
  }
};

JsonValue makeLspPosition(const LineIndex &idx, std::size_t byteOffset) {
  const auto [line, ch] = idx.byteToLsp(byteOffset);
  auto obj = JsonValue::object();
  obj.set("line", line);
  obj.set("character", ch);
  return obj;
}

JsonValue makeLspRange(const LineIndex &idx, compiler::SourceRange range) {
  auto obj = JsonValue::object();
  obj.set("start", makeLspPosition(idx, range.begin));
  obj.set("end", makeLspPosition(idx, std::max(range.begin, range.end)));
  return obj;
}

JsonValue makeLspTextEdit(const LineIndex &idx, compiler::SourceRange range,
                          std::string_view newText) {
  auto obj = JsonValue::object();
  obj.set("range", makeLspRange(idx, range));
  obj.set("newText", newText);
  return obj;
}

std::optional<std::size_t> extractPositionOffset(const JsonValue *params,
                                                 const LineIndex &idx) {
  if (!params)
    return std::nullopt;
  const auto *pos = params->find("position");
  if (!pos)
    return std::nullopt;
  const auto line = pos->getInt("line");
  const auto character = pos->getInt("character");
  if (!line || !character || *line < 0 || *character < 0)
    return std::nullopt;
  return idx.lspToByte(static_cast<std::size_t>(*line),
                       static_cast<std::size_t>(*character));
}

std::optional<compiler::SourceRange> extractLspRange(const JsonValue *rangeVal,
                                                     const LineIndex &idx) {
  if (!rangeVal)
    return std::nullopt;
  const auto *start = rangeVal->find("start");
  const auto *end = rangeVal->find("end");
  if (!start || !end)
    return std::nullopt;
  const auto sl = start->getInt("line");
  const auto sc = start->getInt("character");
  const auto el = end->getInt("line");
  const auto ec = end->getInt("character");
  if (!sl || !sc || !el || !ec || *sl < 0 || *sc < 0 || *el < 0 || *ec < 0)
    return std::nullopt;
  const std::size_t begin = idx.lspToByte(static_cast<std::size_t>(*sl),
                                          static_cast<std::size_t>(*sc));
  const std::size_t finish = idx.lspToByte(static_cast<std::size_t>(*el),
                                           static_cast<std::size_t>(*ec));
  return compiler::SourceRange{std::min(begin, finish), std::max(begin, finish)};
}

int toLspDiagnosticSeverity(compiler::DiagnosticSeverity sev) {
  switch (sev) {
  case compiler::DiagnosticSeverity::Error: return 1;
  case compiler::DiagnosticSeverity::Warning: return 2;
  case compiler::DiagnosticSeverity::Info: return 3;
  case compiler::DiagnosticSeverity::Hint: return 4;
  }
  return 2;
}

int toLspCompletionKind(compiler::CompletionKind kind) {
  switch (kind) {
  case compiler::CompletionKind::Keyword: return 14;
  case compiler::CompletionKind::Snippet: return 15;
  case compiler::CompletionKind::Schema:
  case compiler::CompletionKind::Database: return 9;
  case compiler::CompletionKind::Table:
  case compiler::CompletionKind::View:
  case compiler::CompletionKind::MaterializedView: return 7;
  case compiler::CompletionKind::Column: return 5;
  case compiler::CompletionKind::Alias:
  case compiler::CompletionKind::Variable: return 6;
  case compiler::CompletionKind::Function: return 3;
  case compiler::CompletionKind::Procedure: return 2;
  case compiler::CompletionKind::RoutineParameter: return 25;
  case compiler::CompletionKind::Type: return 22;
  default: return 13;
  }
}

compiler::Dialect parseDialectFromLanguageId(std::string_view langId,
                                             compiler::Dialect fallback) {
  if (langId.empty())
    return fallback;
  std::string lower;
  lower.reserve(langId.size());
  for (unsigned char c : langId)
    lower.push_back(static_cast<char>(std::tolower(c)));
  if (lower == "mysql")
    return compiler::Dialect::MySQL;
  if (lower == "postgres" || lower == "postgresql" || lower == "pgsql")
    return compiler::Dialect::PostgreSQL;
  if (lower == "sqlite")
    return compiler::Dialect::SQLite;
  if (lower == "sqlserver" || lower == "tsql" || lower == "mssql")
    return compiler::Dialect::SQLServer;
  if (lower == "oracle" || lower == "plsql")
    return compiler::Dialect::Oracle;
  if (lower == "snowflake")
    return compiler::Dialect::Snowflake;
  if (const auto parsed = compiler::parseDialectProfile(lower))
    return parsed->dialect;
  return fallback;
}

std::string makeJsonRpcReply(const JsonValue *idVal, JsonValue result) {
  auto msg = JsonValue::object();
  msg.set("jsonrpc", "2.0");
  msg.set("id", idVal ? *idVal : JsonValue(nullptr));
  msg.set("result", std::move(result));
  return dumpJson(msg);
}

std::string makeJsonRpcError(const JsonValue *idVal, int code,
                             std::string_view message) {
  auto err = JsonValue::object();
  err.set("code", code);
  err.set("message", message);
  auto msg = JsonValue::object();
  msg.set("jsonrpc", "2.0");
  msg.set("id", idVal ? *idVal : JsonValue(nullptr));
  msg.set("error", std::move(err));
  return dumpJson(msg);
}

JsonValue outlineNodeToDocumentSymbol(const LineIndex &idx,
                                      const compiler::SqlOutlineNode &node) {
  auto obj = JsonValue::object();
  obj.set("name", node.label.empty() ? std::string("<statement>") : node.label);
  obj.set("kind", 12); // Function / statement container
  const auto rangeJson = makeLspRange(idx, node.range);
  obj.set("range", rangeJson);
  obj.set("selectionRange", rangeJson);
  if (!node.children.empty()) {
    auto children = JsonValue::array();
    for (const auto &ch : node.children)
      children.push(outlineNodeToDocumentSymbol(idx, ch));
    obj.set("children", std::move(children));
  }
  return obj;
}

std::string diagnosticRuleId(const compiler::Diagnostic &d) {
  if (!d.ruleId.empty()) {
    if (const auto desc = optimizer::LintRuleRegistry::instance().findRule(d.ruleId)) {
      if (!desc->code.empty())
        return desc->code;
    }
    return d.ruleId;
  }
  return "QSQL-COMP-" + std::to_string(static_cast<int>(d.code));
}

std::string sarifLevel(compiler::DiagnosticSeverity sev) {
  switch (sev) {
  case compiler::DiagnosticSeverity::Error: return "error";
  case compiler::DiagnosticSeverity::Warning: return "warning";
  case compiler::DiagnosticSeverity::Info:
  case compiler::DiagnosticSeverity::Hint: return "note";
  }
  return "warning";
}

std::string asciiLower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char ch : s)
    out.push_back(static_cast<char>(std::tolower(ch)));
  return out;
}

bool containsCreateKeyword(std::string_view s) {
  const std::string lower = asciiLower(s);
  return lower.find("create") != std::string::npos;
}

std::string fileUriToPath(std::string_view uri) {
  if (uri.compare(0, 7, "file://") == 0) {
    std::string p(uri.substr(7));
    if (p.size() >= 3 && p[0] == '/' &&
        std::isalpha(static_cast<unsigned char>(p[1])) && p[2] == ':') {
      p.erase(p.begin());
    }
    return p;
  }
  return std::string(uri);
}

bool readBoundedLocalFile(std::string_view uri, std::string &out,
                          std::size_t maxBytes = 512 * 1024) {
  const std::string path = fileUriToPath(uri);
  if (path.empty()) return false;
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamoff sz = in.tellg();
  if (sz < 0 || static_cast<std::size_t>(sz) > maxBytes) return false;
  out.resize(static_cast<std::size_t>(sz));
  in.seekg(0, std::ios::beg);
  if (sz > 0 && !in.read(&out[0], sz)) return false;
  return true;
}

std::string uriBasename(std::string_view uri) {
  const std::size_t slash = uri.find_last_of("/\\");
  return slash == std::string_view::npos ? std::string(uri)
                                         : std::string(uri.substr(slash + 1));
}

} // namespace

SqlLspServer::SqlLspServer(LspServerOptions options)
    : options_(std::move(options)), effectiveCatalog_(options_.catalog) {}

void SqlLspServer::setWorkspaceRoot(std::string rootDir, std::string cacheFilePath) {
  workspaceRoot_ = std::move(rootDir);
  workspaceCachePath_ = std::move(cacheFilePath);
}

bool SqlLspServer::loadSchemaSql(std::string_view uri,
                                 std::string_view sql,
                                 std::optional<compiler::Dialect> dialect) {
  if (uri.empty())
    return false;
  externalSchemas_[std::string(uri)] =
      ExternalSchemaDoc{dialect.value_or(options_.defaultDialect), std::string(sql)};
  workspaceIndex_.upsertDocument(
      std::string(uri), compiler::WorkspaceDocKind::ScriptFile,
      dialect.value_or(options_.defaultDialect), sql, options_.language);
  rebuildEffectiveCatalog();
  for (auto &[docUri, doc] : documents_)
    reanalyzeDocument(doc, /*cstAlreadyUpdated=*/true);
  return true;
}

std::optional<cst::IncrementalCstStats>
SqlLspServer::lastCstStats(std::string_view uri) const {
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end())
    return std::nullopt;
  return it->second.lastCstStats;
}

std::optional<optimizer::ScriptCacheAnalysis>
SqlLspServer::lastAnalysisStats(std::string_view uri) const {
  const auto it = documents_.find(std::string(uri));
  if (it == documents_.end())
    return std::nullopt;
  return it->second.lastAnalysisStats;
}

void SqlLspServer::rebuildEffectiveCatalog() {
  ++catalogVersion_;
  effectiveCatalog_ = options_.catalog;
  queryGraph_.setCatalogSnapshot(catalogVersion_, &effectiveCatalog_, options_.names);
  compiler::ScriptContext ddlCtx(options_.defaultDialect, &options_.catalog,
                                 options_.names);
  std::vector<compiler::TableDefinition> discovered;

  auto ingestScript = [&](const std::string &uri, compiler::Dialect dialect,
                          const std::string &sql) {
    if (!containsCreateKeyword(sql))
      return;
    compiler::NameResolutionContext ctx = options_.names;
    ctx.dialect = dialect;
    const auto comp =
        compiler::compile(dialect, sql, options_.language, &ddlCtx, ctx, uri);
    if (!comp)
      return;
    for (const auto &stmt : comp->model) {
      if (stmt.kind != compiler::StatementKind::Create || !stmt.ddl)
        continue;
      if (stmt.ddl->object != compiler::ObjectKind::Table &&
          stmt.ddl->object != compiler::ObjectKind::View &&
          stmt.ddl->object != compiler::ObjectKind::MaterializedView) {
        continue;
      }
      (void)ddlCtx.observe(comp->model, stmt.id);
      if (const auto tbl = ddlCtx.findTable(ctx, stmt.ddl->name))
        discovered.push_back(*tbl);
    }
  };

  for (const auto &[uri, schemaDoc] : externalSchemas_)
    ingestScript(uri, schemaDoc.dialect, schemaDoc.sql);
  for (const auto &[uri, doc] : documents_)
    ingestScript(uri, doc.dialect, doc.text);

  for (const auto &rel : ddlCtx.listRelations(options_.names, 512))
    discovered.push_back(rel);

  auto tableKey = [](const compiler::TableDefinition &t) {
    return asciiLower(t.database) + "." + asciiLower(t.schema) + "." +
           asciiLower(t.name);
  };
  std::unordered_map<std::string, std::size_t> byKey;
  for (std::size_t i = 0; i < effectiveCatalog_.tables.size(); ++i)
    byKey[tableKey(effectiveCatalog_.tables[i])] = i;

  for (auto &tbl : discovered) {
    const std::string k = tableKey(tbl);
    if (const auto it = byKey.find(k); it != byKey.end()) {
      effectiveCatalog_.tables[it->second] = std::move(tbl);
    } else {
      byKey[k] = effectiveCatalog_.tables.size();
      effectiveCatalog_.tables.push_back(std::move(tbl));
    }
  }
}

const std::shared_ptr<compiler::Compilation> &SqlLspServer::ensureCompilation(const OpenDocument &doc) const {
  if (!doc.compilation)
    doc.compilation = detail::ensureLspDocumentCompilation(queryGraph_, doc.uri, doc.dialect, doc.text, options_.language, &effectiveCatalog_, options_.names);
  return doc.compilation;
}

namespace detail { void augmentOpenDocDiagnosticsV16(const compiler::CatalogSnapshot &, compiler::DialectProfile, std::string_view, const compiler::NameResolutionContext &, std::vector<compiler::Diagnostic> &, std::vector<compiler::SqlInlayHint> &); }
void SqlLspServer::reanalyzeDocument(OpenDocument &doc, bool cstAlreadyUpdated) {
  if (!doc.cstSession) { doc.cstSession = std::make_unique<cst::IncrementalCstSession>(doc.dialect, doc.text, options_.language); doc.lastCstStats = doc.cstSession->lastStats(); }
  else if (!cstAlreadyUpdated) { doc.cstSession->reset(doc.text); doc.lastCstStats = doc.cstSession->lastStats(); }
  doc.compilation.reset();
  auto analysis = queryGraph_.analyzeWithExternalCst(doc.uri, doc.cstSession->greenRoot(), doc.text, doc.dialect, detail::withLspUnreferencedLimit(options_.language), &effectiveCatalog_, catalogVersion_, options_.names, options_.lintOptions);
  doc.diagnostics = std::move(analysis.diagnostics);
  doc.inlayHints = std::move(analysis.inlayHints);
  detail::augmentOpenDocDiagnosticsV16(effectiveCatalog_, {doc.dialect, options_.language.extension}, doc.text, options_.names, doc.diagnostics, doc.inlayHints);
  doc.lastAnalysisStats = analysis;
  workspaceIndex_.upsertDocument(doc.uri, compiler::WorkspaceDocKind::QueryTab, doc.dialect, doc.text, options_.language);
}

std::string
SqlLspServer::buildPublishDiagnosticsNotification(const OpenDocument &doc) const {
  const LineIndex idx(doc.text);
  auto diagArr = JsonValue::array();
  for (const auto &d : doc.diagnostics) {
    auto item = JsonValue::object();
    item.set("range", makeLspRange(idx, d.range));
    item.set("severity", toLspDiagnosticSeverity(d.severity));
    item.set("code", diagnosticRuleId(d));
    item.set("source", "quesail-sql");
    item.set("message", d.message); if (detail::isLspUnnecessaryDiagnostic(d)) { auto tags = JsonValue::array(); tags.push(1); item.set("tags", std::move(tags)); }
    diagArr.push(std::move(item));
  }
  auto params = JsonValue::object();
  params.set("uri", doc.uri);
  params.set("version", doc.version);
  params.set("diagnostics", std::move(diagArr));

  auto notif = JsonValue::object();
  notif.set("jsonrpc", "2.0");
  notif.set("method", "textDocument/publishDiagnostics");
  notif.set("params", std::move(params));
  return dumpJson(notif);
}

LspResponse SqlLspServer::handleMessage(std::string_view jsonRpcMessage) {
  LspResponse resp;
  auto parsed = JsonParser(jsonRpcMessage).parseRoot();
  if (!parsed || !parsed->isObject()) {
    resp.outgoingJsonMessages.push_back(
        makeJsonRpcError(nullptr, -32700, "Parse error"));
    return resp;
  }

  const JsonValue *idVal = parsed->find("id");
  const std::string method = parsed->getString("method");
  const JsonValue *params = parsed->find("params");
  if (method.empty()) {
    if (idVal) {
      resp.outgoingJsonMessages.push_back(
          makeJsonRpcError(idVal, -32600, "Invalid Request"));
    }
    return resp;
  }

  if (method == "initialize") {
    if (workspaceRoot_.empty() && params) {
      std::string root = params->getString("rootUri");
      if (root.empty()) root = params->getString("rootPath");
      if (!root.empty()) workspaceRoot_ = fileUriToPath(root);
    }
    if (!workspaceCachePath_.empty()) {
      workspaceIndex_.loadFromFile(workspaceCachePath_);
    }
    if (!workspaceRoot_.empty()) {
      lastWorkspaceScanStats_ = workspaceIndex_.scanDirectory(
          workspaceRoot_, options_.defaultDialect, {}, options_.language);
    }

    auto syncOpts = JsonValue::object();
    syncOpts.set("openClose", true);
    syncOpts.set("change", 2); // TextDocumentSyncKind.Incremental
    syncOpts.set("save", true);

    auto completionOpts = JsonValue::object();
    auto triggers = JsonValue::array();
    triggers.push(".");
    triggers.push(" ");
    triggers.push("(");
    completionOpts.set("triggerCharacters", std::move(triggers));

    auto sigOpts = JsonValue::object();
    auto sigTriggers = JsonValue::array();
    sigTriggers.push("(");
    sigTriggers.push(",");
    sigOpts.set("triggerCharacters", std::move(sigTriggers));

    auto tokenTypes = JsonValue::array();
    for (const char *t : {"keyword", "type", "class", "property", "function",
                          "variable", "string", "number", "comment", "operator",
                          "parameter"}) {
      tokenTypes.push(t);
    }
    auto tokenMods = JsonValue::array();
    tokenMods.push("declaration");
    tokenMods.push("readonly");
    auto legend = JsonValue::object();
    legend.set("tokenTypes", std::move(tokenTypes));
    legend.set("tokenModifiers", std::move(tokenMods));
    auto semOpts = JsonValue::object();
    semOpts.set("legend", std::move(legend));
    semOpts.set("full", true);

    auto renameOpts = JsonValue::object();
    renameOpts.set("prepareProvider", true);

    auto caps = JsonValue::object();
    caps.set("textDocumentSync", std::move(syncOpts));
    caps.set("completionProvider", std::move(completionOpts));
    caps.set("hoverProvider", true);
    caps.set("signatureHelpProvider", std::move(sigOpts));
    caps.set("definitionProvider", true);
    caps.set("referencesProvider", true);
    caps.set("renameProvider", std::move(renameOpts));
    caps.set("callHierarchyProvider", true);
    caps.set("codeActionProvider", true);
    caps.set("documentFormattingProvider", true);
    caps.set("documentRangeFormattingProvider", true);
    caps.set("foldingRangeProvider", true);
    caps.set("selectionRangeProvider", true);
    caps.set("documentSymbolProvider", true);
    caps.set("inlayHintProvider", true);
    caps.set("workspaceSymbolProvider", true);
    caps.set("documentHighlightProvider", true);
    caps.set("linkedEditingRangeProvider", true);
    auto codeLensOpts = JsonValue::object();
    codeLensOpts.set("resolveProvider", false);
    caps.set("codeLensProvider", std::move(codeLensOpts));
    auto execCmdOpts = JsonValue::object();
    auto cmds = JsonValue::array();
    for (const char *c : {"quesail.refactor.subqueryToCte", "quesail.refactor.cteToSubquery",
                          "quesail.refactor.expandSelectStar", "quesail.refactor.extractCommonPredicate",
                          "quesail.refactor.safeRenamePreview", "quesail.refactor.migrationPreview"})
      cmds.push(c);
    execCmdOpts.set("commands", std::move(cmds));
    caps.set("executeCommandProvider", std::move(execCmdOpts));
    caps.set("semanticTokensProvider", std::move(semOpts));

    auto serverInfo = JsonValue::object();
    serverInfo.set("name", "quesail-sql-lsp");
    serverInfo.set("version", "0.62.0");

    auto result = JsonValue::object();
    result.set("capabilities", std::move(caps));
    result.set("serverInfo", std::move(serverInfo));
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(result)));
    return resp;
  }

  if (method == "initialized" || method == "$/cancelRequest" ||
      method == "$/setTrace")
    return resp;

  if (method == "workspace/executeCommand") {
    const std::string cmd = params ? params->getString("command") : "";
    const JsonValue *argsVal = params ? params->find("arguments") : nullptr;
    const std::string argsJson = argsVal ? dumpJson(*argsVal) : "[]";
    std::string targetUri;
    if (argsVal && argsVal->isArray() && !argsVal->asArray()->empty() &&
        argsVal->asArray()->front().isObject())
      targetUri = argsVal->asArray()->front().getString("uri");
    const auto it = documents_.find(targetUri);
    const std::string src = it != documents_.end() ? it->second.text : std::string{};
    const compiler::Dialect dial = it != documents_.end() ? it->second.dialect : options_.defaultDialect;
    const std::string resJson = buildExecuteRefactoringCommandJson(
        cmd, argsJson, targetUri, dial, src, options_.language,
        &effectiveCatalog_, &workspaceIndex_, options_.names);
    JsonParser parser(resJson);
    auto parsed = parser.parseRoot();
    resp.outgoingJsonMessages.push_back(
        makeJsonRpcReply(idVal, parsed ? std::move(*parsed) : JsonValue(nullptr)));
    return resp;
  }

  if (method == "workspace/didChangeConfiguration") {
    const JsonValue *settings = params ? params->find("settings") : nullptr;
    const JsonValue *lintCfg = settings && settings->find("lint")
                                   ? settings->find("lint")
                                   : settings;
    if (lintCfg && lintCfg->isObject()) {
      std::string err;
      if (const auto parsedLint =
              optimizer::LintOptions::parseJsonConfig(dumpJson(*lintCfg), &err)) {
        options_.lintOptions = *parsedLint;
        for (auto &[docUri, doc] : documents_) {
          reanalyzeDocument(doc, /*cstAlreadyUpdated=*/true);
          resp.outgoingJsonMessages.push_back(
              buildPublishDiagnosticsNotification(doc));
        }
      }
    }
    return resp;
  }

  if (method == "workspace/didChangeWatchedFiles") {
    const JsonValue *changes = params ? params->find("changes") : nullptr;
    bool catalogDirty = false;
    if (changes && changes->isArray()) {
      for (const auto &ev : *changes->asArray()) {
        const auto changeType = ev.getInt("type").value_or(0);
        const std::string changedUri = ev.getString("uri");
        if (changedUri.empty())
          continue;
        if (changeType == 3) {
          workspaceIndex_.removeDocument(changedUri);
          externalSchemas_.erase(changedUri);
          catalogDirty = true;
        } else if (changeType == 1 || changeType == 2) {
          std::string content;
          if (readBoundedLocalFile(changedUri, content)) {
            workspaceIndex_.upsertDocument(
                changedUri, compiler::WorkspaceDocKind::ScriptFile,
                options_.defaultDialect, content, options_.language);
            if (containsCreateKeyword(content) ||
                externalSchemas_.find(changedUri) != externalSchemas_.end()) {
              externalSchemas_[changedUri] =
                  ExternalSchemaDoc{options_.defaultDialect, std::move(content)};
              catalogDirty = true;
            }
          }
        }
      }
    }
    if (catalogDirty) {
      rebuildEffectiveCatalog();
      for (auto &[docUri, doc] : documents_) {
        reanalyzeDocument(doc, /*cstAlreadyUpdated=*/true);
        resp.outgoingJsonMessages.push_back(
            buildPublishDiagnosticsNotification(doc));
      }
    }
    return resp;
  }

  if (method == "workspace/symbol") {
    const std::string query =
        asciiLower(params ? params->getString("query") : std::string{});
    auto symbols = JsonValue::array();
    std::size_t count = 0;
    for (const auto &[docUri, doc] : documents_) {
      const LineIndex docIdx(doc.text);
      const auto outline =
          compiler::outlineSql(doc.dialect, doc.text, options_.language);
      for (const auto &root : outline.roots) {
        if (count >= 100)
          break;
        if (!query.empty() &&
            asciiLower(root.label).find(query) == std::string::npos) {
          continue;
        }
        auto loc = JsonValue::object();
        loc.set("uri", docUri);
        loc.set("range", makeLspRange(docIdx, root.range));
        auto sym = JsonValue::object();
        sym.set("name", root.label);
        sym.set("kind", 12);
        sym.set("location", std::move(loc));
        symbols.push(std::move(sym));
        ++count;
      }
    }
    for (const auto &tbl : effectiveCatalog_.tables) {
      if (count >= 100)
        break;
      const std::string fullName =
          tbl.schema.empty() ? tbl.name : (tbl.schema + "." + tbl.name);
      if (!query.empty() &&
          asciiLower(fullName).find(query) == std::string::npos) {
        continue;
      }
      const auto hits = workspaceIndex_.findUsages(tbl.name);
      std::string hitUri;
      compiler::SourceRange hitRange{};
      for (const auto &h : hits) {
        if (h.role == compiler::WorkspaceRefRole::DdlDefinition) {
          hitUri = h.uri;
          hitRange = h.range;
          break;
        }
      }
      if (hitUri.empty() && !hits.empty()) {
        hitUri = hits.front().uri;
        hitRange = hits.front().range;
      }
      if (hitUri.empty())
        continue;
      std::string_view hitSrc;
      if (const auto docIt = documents_.find(hitUri);
          docIt != documents_.end()) {
        hitSrc = docIt->second.text;
      } else if (const auto schIt = externalSchemas_.find(hitUri);
                 schIt != externalSchemas_.end()) {
        hitSrc = schIt->second.sql;
      }
      const LineIndex hitIdx(hitSrc);
      auto loc = JsonValue::object();
      loc.set("uri", hitUri);
      loc.set("range", makeLspRange(hitIdx, hitRange));
      auto sym = JsonValue::object();
      sym.set("name", fullName);
      sym.set("kind", tbl.kind == compiler::ObjectKind::View ? 23 : 5);
      sym.set("location", std::move(loc));
      symbols.push(std::move(sym));
      ++count;
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(symbols)));
    return resp;
  }

  if (method == "shutdown") {
    shutdownRequested_ = true;
    if (!workspaceCachePath_.empty()) {
      workspaceIndex_.saveToFile(workspaceCachePath_);
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, JsonValue(nullptr)));
    return resp;
  }

  if (method == "exit") {
    resp.shouldExit = true;
    resp.exitCode = shutdownRequested_ ? 0 : 1;
    return resp;
  }

  if (method == "textDocument/didOpen") {
    const JsonValue *td = params ? params->find("textDocument") : nullptr;
    if (!td) return resp;
    OpenDocument doc;
    doc.uri = td->getString("uri");
    doc.dialect = parseDialectFromLanguageId(td->getString("languageId"), options_.defaultDialect);
    doc.version = static_cast<int>(td->getInt("version").value_or(0));
    doc.text = td->getString("text");
    doc.cstSession = std::make_unique<cst::IncrementalCstSession>(doc.dialect, doc.text, options_.language);
    doc.lastCstStats = doc.cstSession->lastStats();
    const bool hasDdl = containsCreateKeyword(doc.text);
    const std::string savedUri = doc.uri;
    documents_[savedUri] = std::move(doc);
    if (hasDdl) rebuildEffectiveCatalog();
    auto &stored = documents_.at(savedUri);
    reanalyzeDocument(stored, /*cstAlreadyUpdated=*/true);
    resp.outgoingJsonMessages.push_back(buildPublishDiagnosticsNotification(stored));
    return resp;
  }

  if (method == "textDocument/didChange") {
    const JsonValue *td = params ? params->find("textDocument") : nullptr;
    const JsonValue *changes = params ? params->find("contentChanges") : nullptr;
    if (!td || !changes || !changes->isArray()) return resp;
    const std::string uri = td->getString("uri");
    auto it = documents_.find(uri);
    if (it == documents_.end()) return resp;
    OpenDocument &doc = it->second;
    const bool hadDdl = containsCreateKeyword(doc.text);
    doc.version = static_cast<int>(td->getInt("version").value_or(doc.version + 1));
    if (!doc.cstSession) doc.cstSession = std::make_unique<cst::IncrementalCstSession>(doc.dialect, doc.text, options_.language);
    detail::cancelLspDocumentEpoch(queryGraph_, doc.uri);
    for (const auto &ch : *changes->asArray()) {
      if (const auto *rangeVal = ch.find("range")) {
        const LineIndex idx(doc.text);
        if (const auto range = extractLspRange(rangeVal, idx)) {
          const std::string newText = ch.getString("text");
          detail::applyLspIncrementalEdit(queryGraph_, doc.uri, doc.dialect, options_.language, doc.text, range->begin, range->end, newText);
          doc.text.replace(range->begin, range->end - range->begin, newText);
          doc.lastCstStats = doc.cstSession->applyEdit(cst::TextChange{*range, newText});
        }
      } else if (const auto *fullText = ch.find("text")) {
        if (const auto *s = fullText->asString()) {
          detail::applyLspFullTextEdit(queryGraph_, doc.uri, doc.dialect, options_.language, doc.text, *s);
          doc.text = *s;
          doc.cstSession->reset(doc.text);
          doc.lastCstStats = doc.cstSession->lastStats();
        }
      }
    }
    if (hadDdl || containsCreateKeyword(doc.text)) rebuildEffectiveCatalog();
    reanalyzeDocument(doc, /*cstAlreadyUpdated=*/true);
    resp.outgoingJsonMessages.push_back(buildPublishDiagnosticsNotification(doc));
    return resp;
  }

  if (method == "textDocument/didClose") {
    const JsonValue *td = params ? params->find("textDocument") : nullptr;
    if (td) {
      const std::string uri = td->getString("uri");
      bool hadDdl = false;
      if (const auto it = documents_.find(uri); it != documents_.end())
        hadDdl = containsCreateKeyword(it->second.text);
      documents_.erase(uri);
      detail::removeLspDocumentFromGraph(queryGraph_, uri);
      workspaceIndex_.removeDocument(uri);
      if (hadDdl)
        rebuildEffectiveCatalog();
      auto clearParams = JsonValue::object();
      clearParams.set("uri", uri);
      clearParams.set("diagnostics", JsonValue::array());
      auto notif = JsonValue::object();
      notif.set("jsonrpc", "2.0");
      notif.set("method", "textDocument/publishDiagnostics");
      notif.set("params", std::move(clearParams));
      resp.outgoingJsonMessages.push_back(dumpJson(notif));
    }
    return resp;
  }

  auto resolveTextForUri = [&](const std::string &targetUri, std::string &scratch) -> std::string_view {
    if (const auto docIt = documents_.find(targetUri); docIt != documents_.end())
      return docIt->second.text;
    if (const auto schIt = externalSchemas_.find(targetUri); schIt != externalSchemas_.end())
      return schIt->second.sql;
    if (readBoundedLocalFile(targetUri, scratch))
      return scratch;
    return {};
  };

  if (method == "callHierarchy/incomingCalls") {
    const JsonValue *item = params ? params->find("item") : nullptr;
    const std::string targetName = item ? item->getString("name") : std::string{};
    const std::string targetUri = item ? item->getString("uri") : std::string{};
    auto calls = JsonValue::array();
    if (!targetName.empty()) {
      std::unordered_map<std::string, std::vector<compiler::SourceRange>> grouped;
      std::vector<std::string> uriOrder;
      for (const auto &h : workspaceIndex_.findUsages(targetName)) {
        if (h.uri == targetUri && h.role == compiler::WorkspaceRefRole::DdlDefinition)
          continue;
        auto it = grouped.find(h.uri);
        if (it == grouped.end()) {
          uriOrder.push_back(h.uri);
          grouped.emplace(h.uri, std::vector<compiler::SourceRange>{h.range});
        } else {
          it->second.push_back(h.range);
        }
      }
      for (const auto &callerUri : uriOrder) {
        const auto &ranges = grouped.at(callerUri);
        if (ranges.empty()) continue;
        std::string scratch;
        const std::string_view callerText = resolveTextForUri(callerUri, scratch);
        const LineIndex callerIdx(callerText);
        auto fromObj = JsonValue::object();
        fromObj.set("name", uriBasename(callerUri));
        fromObj.set("kind", 12);
        fromObj.set("uri", callerUri);
        const auto firstLspRange = makeLspRange(callerIdx, ranges.front());
        fromObj.set("range", firstLspRange);
        fromObj.set("selectionRange", firstLspRange);

        auto fromRanges = JsonValue::array();
        for (const auto &r : ranges)
          fromRanges.push(makeLspRange(callerIdx, r));

        auto callObj = JsonValue::object();
        callObj.set("from", std::move(fromObj));
        callObj.set("fromRanges", std::move(fromRanges));
        calls.push(std::move(callObj));
      }
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(calls)));
    return resp;
  }

  if (method == "callHierarchy/outgoingCalls") {
    const JsonValue *item = params ? params->find("item") : nullptr;
    const std::string itemName = item ? item->getString("name") : std::string{};
    const std::string itemUri = item ? item->getString("uri") : std::string{};
    auto calls = JsonValue::array();
    if (!itemUri.empty()) {
      std::string scratch;
      const std::string_view srcView = resolveTextForUri(itemUri, scratch);
      if (!srcView.empty()) {
        const LineIndex srcIdx(srcView);
        std::shared_ptr<compiler::Compilation> comp;
        compiler::Dialect docDialect = options_.defaultDialect;
        if (const auto docIt = documents_.find(itemUri); docIt != documents_.end()) {
          docDialect = docIt->second.dialect;
          comp = ensureCompilation(docIt->second);
        } else {
          if (const auto schIt = externalSchemas_.find(itemUri); schIt != externalSchemas_.end())
            docDialect = schIt->second.dialect;
          comp = std::shared_ptr<compiler::Compilation>(compiler::compile(
              docDialect, std::string(srcView), options_.language,
              &effectiveCatalog_, options_.names, itemUri));
        }
        if (comp) {
          const auto graph = compiler::SqlSymbolGraph::build(
              docDialect, std::string(srcView), *comp);
          std::optional<compiler::SourceRange> stmtBound;
          if (const auto itemRange = extractLspRange(item ? item->find("range") : nullptr, srcIdx)) {
            const auto outline = compiler::outlineSql(docDialect, std::string(srcView), options_.language);
            for (const auto &root : outline.roots) {
              if (root.range.begin <= itemRange->begin && itemRange->begin <= root.range.end) {
                stmtBound = root.range;
                break;
              }
            }
          }
          const std::string selfLow = asciiLower(itemName);
          struct DepBucket {
            std::string name;
            compiler::SqlSymbolKind kind = compiler::SqlSymbolKind::Table;
            std::vector<compiler::SourceRange> refRanges;
          };
          std::unordered_map<std::string, DepBucket> deps;
          std::vector<std::string> depOrder;
          auto addDep = [&](const std::string &name, compiler::SqlSymbolKind kind,
                            compiler::SourceRange range) {
            const std::string depLow = asciiLower(name);
            if (depLow.empty() || depLow == selfLow) return;
            auto it = deps.find(depLow);
            if (it == deps.end()) {
              depOrder.push_back(depLow);
              deps.emplace(depLow, DepBucket{name, kind, {range}});
            } else {
              for (const auto &existing : it->second.refRanges) {
                if (existing.begin == range.begin && existing.end == range.end)
                  return;
              }
              it->second.refRanges.push_back(range);
            }
          };
          for (const auto &ref : graph.references()) {
            if (stmtBound &&
                (ref.range.end < stmtBound->begin || ref.range.begin > stmtBound->end)) {
              continue;
            }
            const auto *sym = graph.findSymbol(ref.symbol);
            if (!sym || sym->name.empty()) continue;
            if (sym->kind != compiler::SqlSymbolKind::Table &&
                sym->kind != compiler::SqlSymbolKind::View &&
                sym->kind != compiler::SqlSymbolKind::Cte &&
                sym->kind != compiler::SqlSymbolKind::Function) {
              continue;
            }
            addDep(sym->name, sym->kind, ref.range);
          }
          for (const auto &q : comp->model.queries) {
            for (const auto &tbl : q.tables) {
              if (tbl.name.empty() || tbl.sourceNameOrigin.end <= tbl.sourceNameOrigin.begin)
                continue;
              if (stmtBound &&
                  (tbl.sourceNameOrigin.end < stmtBound->begin ||
                   tbl.sourceNameOrigin.begin > stmtBound->end)) {
                continue;
              }
              const compiler::SqlSymbolKind k =
                  (tbl.definition && tbl.definition->kind == compiler::ObjectKind::View)
                      ? compiler::SqlSymbolKind::View
                      : compiler::SqlSymbolKind::Table;
              addDep(tbl.name.back(), k, tbl.sourceNameOrigin);
            }
          }

          for (const auto &depLow : depOrder) {
            const auto &bucket = deps.at(depLow);
            std::string targetUri = itemUri;
            compiler::SourceRange targetRange = bucket.refRanges.front();
            for (const auto &h : workspaceIndex_.findUsages(bucket.name)) {
              if (h.role == compiler::WorkspaceRefRole::DdlDefinition ||
                  h.role == compiler::WorkspaceRefRole::ViewDependency) {
                targetUri = h.uri;
                targetRange = h.range;
                break;
              }
            }
            std::string targetScratch;
            const LineIndex targetIdx(resolveTextForUri(targetUri, targetScratch));
            const int symKind =
                bucket.kind == compiler::SqlSymbolKind::Function ? 12
                : bucket.kind == compiler::SqlSymbolKind::View ? 23 : 5;
            auto toObj = JsonValue::object();
            toObj.set("name", bucket.name);
            toObj.set("kind", symKind);
            toObj.set("uri", targetUri);
            const auto targetLspRange = makeLspRange(targetIdx, targetRange);
            toObj.set("range", targetLspRange);
            toObj.set("selectionRange", targetLspRange);

            auto fromRanges = JsonValue::array();
            for (const auto &r : bucket.refRanges)
              fromRanges.push(makeLspRange(srcIdx, r));

            auto callObj = JsonValue::object();
            callObj.set("to", std::move(toObj));
            callObj.set("fromRanges", std::move(fromRanges));
            calls.push(std::move(callObj));
          }
        }
      }
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(calls)));
    return resp;
  }

  // Remaining requests require an open document and an RPC id.
  const JsonValue *td = params ? params->find("textDocument") : nullptr;
  const std::string uri = td ? td->getString("uri") : std::string{};
  auto docIt = documents_.find(uri);
  if (docIt == documents_.end()) {
    if (idVal)
      resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, JsonValue(nullptr)));
    return resp;
  }
  const OpenDocument &doc = docIt->second;
  const LineIndex idx(doc.text);

  if (method == "textDocument/completion") {
    const auto offset = extractPositionOffset(params, idx).value_or(0);
    compiler::CompletionOptions copts; copts.language = options_.language;
    if (doc.cstSession && doc.cstSession->greenRoot()) { copts.cachedCstRoot = doc.cstSession->greenRoot(); copts.cachedCst = copts.cachedCstRoot; copts.cachedCstSource = doc.text; }
    const auto compRes = compiler::completeSql(
        doc.dialect, doc.text, offset, &effectiveCatalog_, options_.names, copts);
    auto items = JsonValue::array();
    for (const auto &it : compRes.items) {
      auto obj = JsonValue::object();
      obj.set("label", it.label);
      obj.set("kind", toLspCompletionKind(it.kind));
      if (!it.detail.empty())
        obj.set("detail", it.detail);
      if (!it.comment.empty())
        obj.set("documentation", it.comment);
      if (!it.insertText.empty()) {
        obj.set("textEdit",
                makeLspTextEdit(idx, it.replacement, it.insertText));
      } else {
        obj.set("insertText", it.label);
      }
      items.push(std::move(obj));
    }
    auto list = JsonValue::object();
    list.set("isIncomplete", compRes.truncated);
    list.set("items", std::move(items));
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(list)));
    return resp;
  }

  if (method == "textDocument/hover") {
    const auto offset = extractPositionOffset(params, idx);
    if (!offset || !ensureCompilation(doc)) {
      resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, JsonValue(nullptr)));
      return resp;
    }
    const auto info = compiler::inspectSqlSymbol(
        doc.dialect, doc.text, *doc.compilation, &effectiveCatalog_,
        options_.names, *offset);
    if (info.kind == compiler::SqlSymbolKind::None && info.detail.empty()) {
      resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, JsonValue(nullptr)));
      return resp;
    }
    std::string md;
    if (!info.qualifiedName.empty())
      md += "`" + info.qualifiedName + "`";
    else if (!info.name.empty())
      md += "`" + info.name + "`";
    if (!info.typeName.empty())
      md += " : `" + info.typeName + "`";
    if (!info.detail.empty())
      md += (md.empty() ? "" : "\n\n") + info.detail;
    if (!info.documentation.empty())
      md += (md.empty() ? "" : "\n\n") + info.documentation;
    auto contents = JsonValue::object();
    contents.set("kind", "markdown");
    contents.set("value", std::move(md));
    auto res = JsonValue::object();
    res.set("contents", std::move(contents));
    if (info.symbolRange.end > info.symbolRange.begin)
      res.set("range", makeLspRange(idx, info.symbolRange));
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(res)));
    return resp;
  }

  if (method == "textDocument/signatureHelp") {
    const auto offset = extractPositionOffset(params, idx).value_or(0);
    const auto sh = compiler::sqlSignatureHelp(doc.dialect, doc.text, offset,
                                               &effectiveCatalog_, options_.names,
                                               options_.language);
    if (sh.signatures.empty()) {
      resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, JsonValue(nullptr)));
      return resp;
    }
    auto sigs = JsonValue::array();
    for (const auto &s : sh.signatures) {
      auto sigObj = JsonValue::object();
      sigObj.set("label", s.label);
      if (!s.documentation.empty())
        sigObj.set("documentation", s.documentation);
      auto paramArr = JsonValue::array();
      for (const auto &p : s.parameters) {
        auto pObj = JsonValue::object();
        pObj.set("label", p.label);
        if (!p.documentation.empty())
          pObj.set("documentation", p.documentation);
        paramArr.push(std::move(pObj));
      }
      sigObj.set("parameters", std::move(paramArr));
      sigs.push(std::move(sigObj));
    }
    auto res = JsonValue::object();
    res.set("signatures", std::move(sigs));
    res.set("activeSignature", sh.activeSignature);
    res.set("activeParameter", sh.activeParameter);
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(res)));
    return resp;
  }

  if (method == "textDocument/definition") {
    const auto offset = extractPositionOffset(params, idx);
    auto locations = JsonValue::array();
    if (offset && ensureCompilation(doc)) {
      const auto info = compiler::inspectSqlSymbolInScript(
          doc.dialect, doc.text, options_.language, &effectiveCatalog_,
          options_.names, *offset);
      if (info.canJumpToDefinition &&
          info.definitionRange.end > info.definitionRange.begin) {
        auto loc = JsonValue::object();
        loc.set("uri", doc.uri);
        loc.set("range", makeLspRange(idx, info.definitionRange));
        locations.push(std::move(loc));
      } else if (!info.name.empty()) {
        const auto hits = workspaceIndex_.findUsages(info.name);
        for (const auto &h : hits) {
          if (h.role == compiler::WorkspaceRefRole::DdlDefinition ||
              h.role == compiler::WorkspaceRefRole::ViewDependency) {
            const auto targetIt = documents_.find(h.uri);
            if (targetIt != documents_.end()) {
              const LineIndex targetIdx(targetIt->second.text);
              auto loc = JsonValue::object();
              loc.set("uri", h.uri);
              loc.set("range", makeLspRange(targetIdx, h.range));
              locations.push(std::move(loc));
            }
          }
        }
      }
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(locations)));
    return resp;
  }

  if (method == "textDocument/references") {
    const auto offset = extractPositionOffset(params, idx);
    auto locations = JsonValue::array();
    if (offset && ensureCompilation(doc)) {
      const auto occs = compiler::collectSymbolOccurrencesInScript(
          doc.dialect, doc.text, options_.language, &effectiveCatalog_, options_.names, *offset);
      for (const auto &o : occs) {
        auto loc = JsonValue::object();
        loc.set("uri", doc.uri);
        loc.set("range", makeLspRange(idx, o.range));
        locations.push(std::move(loc));
      }
      const auto info = compiler::inspectSqlSymbolInScript(
          doc.dialect, doc.text, options_.language, &effectiveCatalog_,
          options_.names, *offset);
      if (!info.name.empty()) {
        for (const auto &h : workspaceIndex_.findUsages(info.name)) {
          if (h.uri == doc.uri)
            continue;
          if (const auto targetIt = documents_.find(h.uri);
              targetIt != documents_.end()) {
            const LineIndex targetIdx(targetIt->second.text);
            auto loc = JsonValue::object();
            loc.set("uri", h.uri);
            loc.set("range", makeLspRange(targetIdx, h.range));
            locations.push(std::move(loc));
          }
        }
      }
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(locations)));
    return resp;
  }

  if (method == "textDocument/prepareRename") {
    const auto offset = extractPositionOffset(params, idx);
    if (!offset || !ensureCompilation(doc)) {
      resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, JsonValue(nullptr)));
      return resp;
    }
    const auto info = compiler::inspectSqlSymbolInScript(
        doc.dialect, doc.text, options_.language, &effectiveCatalog_,
        options_.names, *offset);
    if (info.kind == compiler::SqlSymbolKind::None ||
        info.symbolRange.end <= info.symbolRange.begin || info.name.empty()) {
      resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, JsonValue(nullptr)));
      return resp;
    }
    auto res = JsonValue::object();
    res.set("range", makeLspRange(idx, info.symbolRange));
    res.set("placeholder", info.name);
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(res)));
    return resp;
  }

  if (method == "textDocument/prepareCallHierarchy") {
    const auto offset = extractPositionOffset(params, idx);
    auto items = JsonValue::array();
    if (offset && ensureCompilation(doc)) {
      const auto info = compiler::inspectSqlSymbolInScript(
          doc.dialect, doc.text, options_.language, &effectiveCatalog_,
          options_.names, *offset);
      if (!info.name.empty() && info.symbolRange.end > info.symbolRange.begin &&
          (info.kind == compiler::SqlSymbolKind::Table ||
           info.kind == compiler::SqlSymbolKind::View ||
           info.kind == compiler::SqlSymbolKind::Cte ||
           info.kind == compiler::SqlSymbolKind::Function)) {
        const int symKind =
            info.kind == compiler::SqlSymbolKind::Function ? 12
            : info.kind == compiler::SqlSymbolKind::View ? 23 : 5;
        auto item = JsonValue::object();
        item.set("name", info.name);
        item.set("kind", symKind);
        item.set("uri", doc.uri);
        const auto lspRange = makeLspRange(idx, info.symbolRange);
        item.set("range", lspRange);
        item.set("selectionRange", lspRange);
        items.push(std::move(item));
      }
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(items)));
    return resp;
  }

  if (method == "textDocument/rename") {
    const auto offset = extractPositionOffset(params, idx);
    const std::string newName = params ? params->getString("newName") : std::string{};
    if (!offset || newName.empty() || !ensureCompilation(doc)) {
      resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, JsonValue(nullptr)));
      return resp;
    }
    auto changes = JsonValue::object();
    const auto localPlan = compiler::computeSqlRenameEditsInScript(
        doc.dialect, doc.text, options_.language, &effectiveCatalog_,
        options_.names, *offset, newName);
    if (localPlan.ok && !localPlan.edits.empty()) {
      auto edits = JsonValue::array();
      for (const auto &e : localPlan.edits)
        edits.push(makeLspTextEdit(idx, e.range, e.replacement));
      changes.set(doc.uri, std::move(edits));
    }

    const auto info = compiler::inspectSqlSymbol(
        doc.dialect, doc.text, *doc.compilation, &effectiveCatalog_,
        options_.names, *offset);
    if (!info.name.empty() && documents_.size() > 1) {
      const auto plan =
          workspaceIndex_.computeWorkspaceRename(info.name, newName);
      if (plan.ok) {
        for (const auto &fe : plan.fileEdits) {
          if (fe.uri == doc.uri && localPlan.ok && !localPlan.edits.empty())
            continue;
          if (const auto targetIt = documents_.find(fe.uri);
              targetIt != documents_.end()) {
            const LineIndex targetIdx(targetIt->second.text);
            auto edits = JsonValue::array();
            for (const auto &e : fe.edits)
              edits.push(makeLspTextEdit(targetIdx, e.range, e.replacement));
            changes.set(fe.uri, std::move(edits));
          }
        }
      }
    }
    auto editObj = JsonValue::object();
    editObj.set("changes", std::move(changes));
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(editObj)));
    return resp;
  }

  if (method == "textDocument/documentHighlight") {
    const auto offset = extractPositionOffset(params, idx);
    auto arr = JsonValue::array();
    if (offset && ensureCompilation(doc)) {
      const auto graph = compiler::SqlSymbolGraph::build(
          doc.dialect, doc.text, *doc.compilation);
      if (const auto *sym = graph.symbolAtOffset(*offset)) {
        for (const auto &ref : graph.referencesFor(sym->id)) {
          if (ref.range.end <= ref.range.begin || ref.range.end > doc.text.size())
            continue;
          auto hl = JsonValue::object();
          hl.set("range", makeLspRange(idx, ref.range));
          const int kind =
              (ref.role == compiler::SymbolRole::Write ||
               ref.role == compiler::SymbolRole::Declaration)
                  ? 3
                  : 2;
          hl.set("kind", kind);
          arr.push(std::move(hl));
        }
      } else {
        for (const auto &o : compiler::collectSymbolOccurrencesInScript(
                 doc.dialect, doc.text, options_.language, &effectiveCatalog_, options_.names, *offset)) {
          if (o.range.end <= o.range.begin || o.range.end > doc.text.size())
            continue;
          auto hl = JsonValue::object();
          hl.set("range", makeLspRange(idx, o.range));
          hl.set("kind", o.isWrite ? 3 : 2);
          arr.push(std::move(hl));
        }
      }
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(arr)));
    return resp;
  }

  if (method == "textDocument/linkedEditingRange") {
    const auto offset = extractPositionOffset(params, idx);
    if (!offset || !ensureCompilation(doc)) {
      resp.outgoingJsonMessages.push_back(
          makeJsonRpcReply(idVal, JsonValue(nullptr)));
      return resp;
    }
    const auto graph = compiler::SqlSymbolGraph::build(
        doc.dialect, doc.text, *doc.compilation);
    const auto *sym = graph.symbolAtOffset(*offset);
    if (!sym ||
        (sym->kind != compiler::SqlSymbolKind::Alias &&
         sym->kind != compiler::SqlSymbolKind::Cte &&
         sym->kind != compiler::SqlSymbolKind::Parameter)) {
      resp.outgoingJsonMessages.push_back(
          makeJsonRpcReply(idVal, JsonValue(nullptr)));
      return resp;
    }
    std::vector<compiler::SourceRange> linked;
    for (const auto &ref : graph.referencesFor(sym->id)) {
      if (ref.range.end > ref.range.begin && ref.range.end <= doc.text.size()) {
        linked.push_back(ref.range);
      }
    }
    std::sort(linked.begin(), linked.end(),
              [](const compiler::SourceRange &a, const compiler::SourceRange &b) {
                return a.begin != b.begin ? a.begin < b.begin : a.end < b.end;
              });
    linked.erase(
        std::unique(linked.begin(), linked.end(),
                    [](const compiler::SourceRange &a,
                       const compiler::SourceRange &b) {
                      return a.begin == b.begin && a.end == b.end;
                    }),
        linked.end());
    if (linked.size() < 2) {
      resp.outgoingJsonMessages.push_back(
          makeJsonRpcReply(idVal, JsonValue(nullptr)));
      return resp;
    }
    auto ranges = JsonValue::array();
    for (const auto &r : linked)
      ranges.push(makeLspRange(idx, r));
    auto res = JsonValue::object();
    res.set("ranges", std::move(ranges));
    res.set("wordPattern", "[A-Za-z0-9_$]+");
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(res)));
    return resp;
  }

  if (method == "textDocument/codeLens") {
    auto lenses = JsonValue::array();
    if (ensureCompilation(doc)) {
      const auto graph = compiler::SqlSymbolGraph::build(
          doc.dialect, doc.text, *doc.compilation);
      constexpr std::size_t kMaxLenses = 64;
      std::size_t count = 0;
      for (const auto &sym : graph.symbols()) {
        if (count >= kMaxLenses)
          break;
        if (sym.isImplicit || sym.name.empty() ||
            sym.declarationRange.end <= sym.declarationRange.begin ||
            sym.declarationRange.end > doc.text.size()) {
          continue;
        }
        if (sym.kind != compiler::SqlSymbolKind::Table &&
            sym.kind != compiler::SqlSymbolKind::View &&
            sym.kind != compiler::SqlSymbolKind::Cte &&
            sym.kind != compiler::SqlSymbolKind::Function) {
          continue;
        }
        std::size_t refCount = 0;
        for (const auto &ref : graph.referencesFor(sym.id)) {
          if (ref.role != compiler::SymbolRole::Declaration)
            ++refCount;
        }
        if (sym.kind != compiler::SqlSymbolKind::Cte) {
          for (const auto &hit : workspaceIndex_.findUsages(sym.name)) {
            if (hit.uri != doc.uri &&
                hit.role != compiler::WorkspaceRefRole::DdlDefinition) {
              ++refCount;
            }
          }
        }
        auto cmd = JsonValue::object();
        cmd.set("title", std::to_string(refCount) +
                             (refCount == 1 ? " reference" : " references"));
        cmd.set("command", "quesail.showReferences");
        auto args = JsonValue::array();
        args.push(doc.uri);
        args.push(sym.name);
        cmd.set("arguments", std::move(args));

        auto lens = JsonValue::object();
        lens.set("range", makeLspRange(idx, sym.declarationRange));
        lens.set("command", std::move(cmd));
        lenses.push(std::move(lens));
        ++count;
      }
    }
    resp.outgoingJsonMessages.push_back(
        makeJsonRpcReply(idVal, std::move(lenses)));
    return resp;
  }

  if (method == "textDocument/codeAction") {
    const auto reqRange =
        extractLspRange(params ? params->find("range") : nullptr, idx)
            .value_or(compiler::SourceRange{0, doc.text.size()});
    auto actions = JsonValue::array();
    auto pushQuickFix = [&](const compiler::QuickFix &qf) {
      auto act = JsonValue::object();
      act.set("title", qf.title);
      act.set("kind", "quickfix");
      if (qf.isPreferred) act.set("isPreferred", true);
      auto edits = JsonValue::array();
      for (const auto &te : qf.edits) edits.push(makeLspTextEdit(idx, te.range, te.replacement));
      auto changes = JsonValue::object();
      changes.set(doc.uri, std::move(edits));
      auto wsEdit = JsonValue::object();
      wsEdit.set("changes", std::move(changes));
      act.set("edit", std::move(wsEdit));
      actions.push(std::move(act));
    };

    if (doc.cstSession && doc.cstSession->greenRoot()) { for (const auto &qf : optimizer::computeCstLintQuickFixes(*doc.cstSession->greenRoot(), doc.text)) { bool inRange = false; for (const auto &te : qf.edits) if (!(te.range.end < reqRange.begin || te.range.begin > reqRange.end)) inRange = true; if (inRange) pushQuickFix(qf); } }
    if (ensureCompilation(doc)) {
      for (const auto &qf : compiler::computeSqlQuickFixes(
               doc.dialect, doc.text, *doc.compilation, &effectiveCatalog_,
               options_.names, reqRange.begin)) {
        pushQuickFix(qf);
      }
      for (const auto &actJson : buildRefactoringCodeActionJsons(
               doc.uri, doc.dialect, doc.text, *doc.compilation, reqRange,
               options_.language, &effectiveCatalog_, &workspaceIndex_, options_.names)) {
        if (auto parsedAct = JsonParser(actJson).parseRoot())
          actions.push(std::move(*parsedAct));
      }
    }
    for (const auto &d : doc.diagnostics) {
      const bool overlaps =
          !(d.range.end < reqRange.begin || d.range.begin > reqRange.end);
      if (!overlaps)
        continue;
      for (const auto &qf : d.quickFixes)
        pushQuickFix(qf);
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(actions)));
    return resp;
  }

  if (method == "textDocument/formatting" || method == "textDocument/rangeFormatting") {
    compiler::FormatOptions fmtOpts;
    fmtOpts.language = options_.language; fmtOpts.bestEffortOnSyntaxError = true;
    const auto effStyle = compiler::resolveFormatStyleForUri(doc.dialect, options_.formatStyle, doc.uri);
    auto edits = JsonValue::array();
    if (method == "textDocument/rangeFormatting") {
      const auto reqRange =
          extractLspRange(params ? params->find("range") : nullptr, idx)
              .value_or(compiler::SourceRange{0, doc.text.size()});
      const auto cstRes = cst::formatStatementRangePreservingTrivia(
          doc.dialect, doc.text, reqRange, effStyle, fmtOpts);
      if (cstRes.ok) {
        for (const auto &ed : cstRes.edits) {
          if (ed.range.begin < ed.range.end || !ed.replacement.empty())
            edits.push(makeLspTextEdit(idx, ed.range, ed.replacement));
        }
      } else {
        const auto formatted = cst::formatSqlRangePreferred(
            doc.dialect, doc.text, reqRange, effStyle, fmtOpts);
        if (formatted.ok() && formatted.sql != doc.text)
          edits.push(makeLspTextEdit(idx, {0, doc.text.size()}, formatted.sql));
      }
    }
    if (method == "textDocument/formatting") {
      const auto formatted = cst::formatSqlPreferred(
          doc.dialect, doc.text, effStyle, fmtOpts);
      if (formatted.ok() && formatted.sql != doc.text)
        edits.push(makeLspTextEdit(idx, {0, doc.text.size()}, formatted.sql));
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(edits)));
    return resp;
  }

  if (method == "textDocument/foldingRange") {
    auto folds = JsonValue::array();
    if (doc.cstSession) {
      auto red = doc.cstSession->redRoot();
      for (const auto &reg : cst::computeCstFoldRegions(*red, doc.text)) {
        const auto [sLine, _sc] = idx.byteToLsp(reg.range.begin);
        const auto [eLine, _ec] = idx.byteToLsp(reg.range.end);
        if (eLine <= sLine)
          continue;
        auto obj = JsonValue::object();
        obj.set("startLine", sLine);
        obj.set("endLine", eLine);
        obj.set("kind", "region");
        folds.push(std::move(obj));
      }
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(folds)));
    return resp;
  }

  if (method == "textDocument/selectionRange") {
    auto result = JsonValue::array();
    const JsonValue *positions = params ? params->find("positions") : nullptr;
    if (doc.cstSession && positions && positions->isArray()) {
      auto red = doc.cstSession->redRoot();
      for (const auto &posVal : *positions->asArray()) {
        const auto l = posVal.getInt("line").value_or(0);
        const auto c = posVal.getInt("character").value_or(0);
        const std::size_t off = idx.lspToByte(
            static_cast<std::size_t>(std::max<long long>(0, l)),
            static_cast<std::size_t>(std::max<long long>(0, c)));
        const auto chain =
            cst::computeCstSelectionChain(*red, compiler::SourceRange{off, off});
        JsonValue current(nullptr);
        // Build from outermost to innermost so innermost wraps the parent chain.
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
          auto sr = JsonValue::object();
          sr.set("range", makeLspRange(idx, *it));
          if (!current.isNull())
            sr.set("parent", std::move(current));
          current = std::move(sr);
        }
        if (current.isNull()) {
          auto sr = JsonValue::object();
          sr.set("range", makeLspRange(idx, {off, off}));
          current = std::move(sr);
        }
        result.push(std::move(current));
      }
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(result)));
    return resp;
  }

  if (method == "textDocument/documentSymbol") {
    const auto outline = detail::resolveLspDocumentOutline(queryGraph_, doc.uri, doc.dialect, doc.text, options_.language);
    auto symbols = JsonValue::array();
    for (const auto &root : outline.roots)
      symbols.push(outlineNodeToDocumentSymbol(idx, root));
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(symbols)));
    return resp;
  }

  if (method == "textDocument/inlayHint") {
    auto hints = JsonValue::array();
    for (const auto &h : doc.inlayHints) {
      auto obj = JsonValue::object();
      obj.set("position", makeLspPosition(idx, h.offset));
      obj.set("label", h.label);
      obj.set("kind",
              h.kind == compiler::SqlInlayHintKind::ParameterName ? 2 : 1);
      obj.set("paddingLeft", true);
      obj.set("paddingRight", false);
      hints.push(std::move(obj));
    }
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(hints)));
    return resp;
  }

  if (method == "textDocument/semanticTokens/full") {
    auto dataArr = JsonValue::array();
    if (ensureCompilation(doc)) {
      const auto graph = compiler::SqlSymbolGraph::build(
          doc.dialect, doc.text, *doc.compilation);
      auto symbolTypeForRange =
          [&](compiler::SourceRange r) -> std::pair<int, int> {
        for (const auto &ref : graph.references()) {
          if (ref.range.begin <= r.begin && ref.range.end >= r.end) {
            const auto *sym = graph.findSymbol(ref.symbol);
            int typeIdx = 5;
            if (sym) {
              switch (sym->kind) {
              case compiler::SqlSymbolKind::Table:
              case compiler::SqlSymbolKind::View:
              case compiler::SqlSymbolKind::Cte: case compiler::SqlSymbolKind::Package: case compiler::SqlSymbolKind::Schema: case compiler::SqlSymbolKind::Database: case compiler::SqlSymbolKind::Trigger: case compiler::SqlSymbolKind::Sequence: case compiler::SqlSymbolKind::Index: case compiler::SqlSymbolKind::Event: case compiler::SqlSymbolKind::Type:
                typeIdx = 2;
                break;
              case compiler::SqlSymbolKind::Column:
                typeIdx = 3;
                break;
              case compiler::SqlSymbolKind::Function: case compiler::SqlSymbolKind::Procedure:
                typeIdx = 4;
                break;
              case compiler::SqlSymbolKind::Alias:
                typeIdx = 5;
                break;
              case compiler::SqlSymbolKind::Parameter: case compiler::SqlSymbolKind::Variable: case compiler::SqlSymbolKind::Constant: case compiler::SqlSymbolKind::Cursor:
                typeIdx = 10;
                break;
              case compiler::SqlSymbolKind::None:
                typeIdx = 5;
                break;
              }
            }
            const int modBits =
                ref.role == compiler::SymbolRole::Declaration ? 1 : 0;
            return {typeIdx, modBits};
          }
        }
        return {-1, 0};
      };

      std::size_t prevLine = 0;
      std::size_t prevChar = 0;
      auto emitLineSeg = [&](std::size_t line, std::size_t startChar,
                             std::size_t len, int typeIdx, int modBits) {
        if (len == 0)
          return;
        const std::size_t deltaLine = line - prevLine;
        const std::size_t deltaChar =
            deltaLine == 0 ? (startChar >= prevChar ? startChar - prevChar : 0)
                           : startChar;
        if (deltaLine == 0 && startChar < prevChar)
          return;
        dataArr.push(deltaLine);
        dataArr.push(deltaChar);
        dataArr.push(len);
        dataArr.push(typeIdx);
        dataArr.push(modBits);
        prevLine = line;
        prevChar = startChar;
      };

      for (const auto &tok : doc.compilation->tokens) {
        if (tok.kind == compiler::TokenKind::End ||
            tok.range.end <= tok.range.begin ||
            tok.range.end > doc.text.size()) {
          continue;
        }
        int typeIdx = -1;
        int modBits = 0;
        switch (tok.kind) {
        case compiler::TokenKind::Comment: typeIdx = 8; break;
        case compiler::TokenKind::String:
        case compiler::TokenKind::BinaryLiteral: typeIdx = 6; break;
        case compiler::TokenKind::Number: typeIdx = 7; break;
        case compiler::TokenKind::Parameter:
        case compiler::TokenKind::Variable: typeIdx = 10; break;
        case compiler::TokenKind::Symbol: typeIdx = 9; break;
        case compiler::TokenKind::Word:
        case compiler::TokenKind::Identifier: {
          const auto mapped = symbolTypeForRange(tok.range);
          if (mapped.first >= 0) {
            typeIdx = mapped.first;
            modBits = mapped.second;
          } else if (tok.kind == compiler::TokenKind::Word) {
            typeIdx = 0;
          }
          break;
        }
        default: break;
        }
        if (typeIdx < 0)
          continue;

        const auto [sLine, sChar] = idx.byteToLsp(tok.range.begin);
        const auto [eLine, eChar] = idx.byteToLsp(tok.range.end);
        if (sLine == eLine) {
          emitLineSeg(sLine, sChar, eChar >= sChar ? eChar - sChar : 0,
                      typeIdx, modBits);
        } else {
          std::size_t pos = tok.range.begin;
          for (std::size_t ln = sLine; ln <= eLine && pos < tok.range.end; ++ln) {
            const std::size_t segEnd = [&] {
              std::size_t p = pos;
              while (p < tok.range.end && doc.text[p] != '\n')
                ++p;
              return p;
            }();
            const auto [ls, cs] = idx.byteToLsp(pos);
            const auto [le, ce] = idx.byteToLsp(segEnd);
            if (ls == le && ce > cs)
              emitLineSeg(ls, cs, ce - cs, typeIdx, modBits);
            pos = segEnd + 1;
          }
        }
      }
    }
    auto res = JsonValue::object();
    res.set("data", std::move(dataArr));
    resp.outgoingJsonMessages.push_back(makeJsonRpcReply(idVal, std::move(res)));
    return resp;
  }

  if (idVal) {
    resp.outgoingJsonMessages.push_back(
        makeJsonRpcError(idVal, -32601, "Method not found: " + method));
  }
  return resp;
}

bool SqlLspServer::readFramedMessage(std::istream &in,
                                     std::string &payloadOut) {
  std::size_t contentLength = 0;
  bool sawLength = false;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.empty())
      break;
    const std::string_view prefix = "Content-Length:";
    if (line.size() >= prefix.size()) {
      bool match = true;
      for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(line[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
          match = false;
          break;
        }
      }
      if (match) {
        std::size_t p = prefix.size();
        while (p < line.size() &&
               (line[p] == ' ' || line[p] == '\t'))
          ++p;
        const auto parsed = compiler::parseStrictUint64(std::string_view(line).substr(p));
        if (!parsed) return false;
        contentLength = static_cast<std::size_t>(*parsed);
        sawLength = true;
      }
    }
  }
  if (!sawLength)
    return false;
  payloadOut.assign(contentLength, '\0');
  if (contentLength > 0) {
    in.read(&payloadOut[0], static_cast<std::streamsize>(contentLength));
    if (static_cast<std::size_t>(in.gcount()) != contentLength)
      return false;
  }
  return true;
}

void SqlLspServer::writeFramedMessage(std::ostream &out,
                                      std::string_view payload) {
  out << "Content-Length: " << payload.size() << "\r\n\r\n" << payload;
  out.flush();
}

int SqlLspServer::runStdioLoop(std::istream &in, std::ostream &out) {
  std::string payload;
  while (readFramedMessage(in, payload)) {
    const auto response = handleMessage(payload);
    for (const auto &msg : response.outgoingJsonMessages)
      writeFramedMessage(out, msg);
    if (response.shouldExit)
      return response.exitCode;
  }
  return shutdownRequested_ ? 0 : 0;
}

std::string formatLintDiagnosticsAsSarif(
    std::string_view artifactUri,
    std::string_view source,
    const std::vector<compiler::Diagnostic> &diagnostics,
    std::string_view toolVersion) {
  const LineIndex idx(source);
  const auto &allRules = optimizer::LintRuleRegistry::instance().allRules();

  std::unordered_map<std::string, std::size_t> seenRuleIdx;
  auto rulesArr = JsonValue::array();
  auto ensureRule = [&](const std::string &id,
                        const compiler::Diagnostic *diag) -> std::size_t {
    if (const auto it = seenRuleIdx.find(id); it != seenRuleIdx.end())
      return it->second;
    const std::size_t idxPos = rulesArr.asArray()->size();
    seenRuleIdx[id] = idxPos;
    auto ruleObj = JsonValue::object();
    ruleObj.set("id", id);
    if (const auto desc = optimizer::LintRuleRegistry::instance().findRule(id)) {
      ruleObj.set("name", desc->id);
      auto shortDesc = JsonValue::object();
      shortDesc.set("text", desc->title);
      ruleObj.set("shortDescription", std::move(shortDesc));
      auto fullDesc = JsonValue::object();
      fullDesc.set("text", desc->description);
      ruleObj.set("fullDescription", std::move(fullDesc));
    } else if (diag) {
      auto shortDesc = JsonValue::object();
      shortDesc.set("text", diag->message);
      ruleObj.set("shortDescription", std::move(shortDesc));
    }
    rulesArr.push(std::move(ruleObj));
    return idxPos;
  };
  for (const auto &r : allRules)
    ensureRule(r.code.empty() ? r.id : r.code, nullptr);

  auto resultsArr = JsonValue::array();
  for (const auto &d : diagnostics) {
    const std::string rId = diagnosticRuleId(d);
    const std::size_t ruleIdx = ensureRule(rId, &d);

    auto msgObj = JsonValue::object();
    msgObj.set("text", d.message);

    auto artLoc = JsonValue::object();
    artLoc.set("uri", artifactUri);

    const auto [sLine, sCol] = idx.byteToLsp(d.range.begin);
    const auto [eLine, eCol] =
        idx.byteToLsp(std::max(d.range.begin, d.range.end));
    auto region = JsonValue::object();
    region.set("startLine", sLine + 1);
    region.set("startColumn", sCol + 1);
    region.set("endLine", eLine + 1);
    region.set("endColumn", eCol + 1);

    auto physLoc = JsonValue::object();
    physLoc.set("artifactLocation", std::move(artLoc));
    physLoc.set("region", std::move(region));

    auto loc = JsonValue::object();
    loc.set("physicalLocation", std::move(physLoc));

    auto locs = JsonValue::array();
    locs.push(std::move(loc));

    auto resObj = JsonValue::object();
    resObj.set("ruleId", rId);
    resObj.set("ruleIndex", ruleIdx);
    resObj.set("level", sarifLevel(d.severity));
    resObj.set("message", std::move(msgObj));
    resObj.set("locations", std::move(locs));
    resultsArr.push(std::move(resObj));
  }

  auto driver = JsonValue::object();
  driver.set("name", "quesail-sql");
  driver.set("version", toolVersion);
  driver.set("informationUri", "https://github.com/duhbbx/Quesail");
  driver.set("rules", std::move(rulesArr));

  auto tool = JsonValue::object();
  tool.set("driver", std::move(driver));

  auto run = JsonValue::object();
  run.set("tool", std::move(tool));
  run.set("results", std::move(resultsArr));

  auto runs = JsonValue::array();
  runs.push(std::move(run));

  auto sarif = JsonValue::object();
  sarif.set(
      "$schema",
      "https://raw.githubusercontent.com/oasis-tcs/sarif-spec/main/sarif-2.1/schema/sarif-schema-2.1.0.json");
  sarif.set("version", "2.1.0");
  sarif.set("runs", std::move(runs));
  return dumpJson(sarif);
}

std::string formatLintDiagnosticsAsJson(
    std::string_view artifactUri,
    std::string_view source,
    const std::vector<compiler::Diagnostic> &diagnostics) {
  const LineIndex idx(source);
  auto items = JsonValue::array();
  for (const auto &d : diagnostics) {
    const auto [sLine, sCol] = idx.byteToLsp(d.range.begin);
    const auto [eLine, eCol] =
        idx.byteToLsp(std::max(d.range.begin, d.range.end));
    auto obj = JsonValue::object();
    obj.set("ruleId", diagnosticRuleId(d));
    obj.set("severity", sarifLevel(d.severity));
    obj.set("message", d.message);
    obj.set("startLine", sLine + 1);
    obj.set("startColumn", sCol + 1);
    obj.set("endLine", eLine + 1);
    obj.set("endColumn", eCol + 1);
    items.push(std::move(obj));
  }
  auto root = JsonValue::object();
  root.set("uri", artifactUri);
  root.set("count", diagnostics.size());
  root.set("diagnostics", std::move(items));
  return dumpJson(root);
}

} // namespace quesail::sql::lsp
