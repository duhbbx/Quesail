#include "quesail/sql/compiler/dialect_manifest.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <variant>

namespace quesail::sql::compiler {
namespace {

std::string lowerAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string trimAscii(std::string_view sv) {
  std::size_t b = 0;
  std::size_t e = sv.size();
  while (b < e && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n')) ++b;
  while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\r' || sv[e - 1] == '\n')) --e;
  return std::string(sv.substr(b, e - b));
}

// Stable string intern pool so DialectSpec::string_view fields never dangle
// after a temporary DialectManifest is destroyed.
std::string_view internStableString(std::string_view text) {
  static std::mutex mu;
  static std::unordered_set<std::string> pool;
  std::lock_guard<std::mutex> lock(mu);
  auto [it, inserted] = pool.emplace(text);
  (void)inserted;
  return *it;
}

// ---------------- Strict C++17 JSON parser ----------------
struct JsonNode;
using JsonArray = std::vector<JsonNode>;
using JsonObject = std::vector<std::pair<std::string, JsonNode>>;

struct JsonNode {
  std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, JsonArray, JsonObject> val = nullptr;

  const bool *asBool() const { return std::get_if<bool>(&val); }
  const std::string *asString() const { return std::get_if<std::string>(&val); }
  const JsonArray *asArray() const { return std::get_if<JsonArray>(&val); }
  const JsonObject *asObject() const { return std::get_if<JsonObject>(&val); }

  const JsonNode *find(std::string_view key) const {
    const auto *obj = asObject();
    if (!obj) return nullptr;
    for (const auto &kv : *obj) {
      if (kv.first == key) return &kv.second;
    }
    return nullptr;
  }
};

class StrictJsonParser {
public:
  explicit StrictJsonParser(std::string_view s) : s_(s) {}

  bool parseRoot(JsonNode &out, std::string &err) {
    if (s_.size() > kDialectManifestMaxBytes) {
      err = "manifest JSON exceeds maximum size of 256 KB";
      return false;
    }
    skipWs();
    if (pos_ >= s_.size()) {
      err = "manifest JSON is empty";
      return false;
    }
    if (!parseValue(out, 0, err)) return false;
    skipWs();
    if (pos_ != s_.size()) {
      err = "unexpected trailing content after JSON document";
      return false;
    }
    return true;
  }

private:
  void skipWs() {
    while (pos_ < s_.size() &&
           (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
      ++pos_;
    }
  }

  static void appendUtf8(std::uint32_t cp, std::string &out) {
    if (cp <= 0x7Fu) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
      out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
      out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
      out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
  }

  bool parseHex4(std::uint32_t &out) {
    if (pos_ + 4 > s_.size()) return false;
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = s_[pos_++];
      v <<= 4;
      if (ch >= '0' && ch <= '9') v |= static_cast<std::uint32_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f') v |= static_cast<std::uint32_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F') v |= static_cast<std::uint32_t>(ch - 'A' + 10);
      else return false;
    }
    out = v;
    return true;
  }

  bool parseString(std::string &out, std::string &err) {
    skipWs();
    if (pos_ >= s_.size() || s_[pos_] != '"') {
      err = "expected JSON string";
      return false;
    }
    ++pos_;
    out.clear();
    while (pos_ < s_.size()) {
      const unsigned char uc = static_cast<unsigned char>(s_[pos_++]);
      if (uc == '"') return true;
      if (uc < 0x20u) {
        err = "unescaped control character in JSON string";
        return false;
      }
      if (uc == '\\') {
        if (pos_ >= s_.size()) {
          err = "unterminated escape sequence in JSON string";
          return false;
        }
        const char esc = s_[pos_++];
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
          std::uint32_t cp = 0;
          if (!parseHex4(cp)) {
            err = "invalid \\u escape sequence in JSON string";
            return false;
          }
          if (cp >= 0xD800u && cp <= 0xDBFFu) {
            if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
              err = "unpaired high UTF-16 surrogate in JSON string";
              return false;
            }
            pos_ += 2;
            std::uint32_t lo = 0;
            if (!parseHex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) {
              err = "invalid low UTF-16 surrogate in JSON string";
              return false;
            }
            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
          } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
            err = "unexpected low UTF-16 surrogate in JSON string";
            return false;
          }
          appendUtf8(cp, out);
          break;
        }
        default:
          err = std::string("invalid escape sequence '\\") + esc + "' in JSON string";
          return false;
        }
      } else {
        out.push_back(static_cast<char>(uc));
      }
    }
    err = "unterminated JSON string";
    return false;
  }

  bool parseNumber(JsonNode &out, std::string &err) {
    const std::size_t start = pos_;
    if (s_[pos_] == '-') ++pos_;
    if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
      err = "invalid JSON number";
      return false;
    }
    if (s_[pos_] == '0') {
      ++pos_;
      if (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        err = "leading zero not allowed in JSON number";
        return false;
      }
    } else {
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    bool isFloat = false;
    if (pos_ < s_.size() && s_[pos_] == '.') {
      isFloat = true;
      ++pos_;
      if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        err = "expected digit after decimal point in JSON number";
        return false;
      }
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      isFloat = true;
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        err = "expected digit in JSON number exponent";
        return false;
      }
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    const std::string_view token = s_.substr(start, pos_ - start);
    if (isFloat) {
      const auto parsed = parseStrictDouble(token);
      if (!parsed) {
        err = "JSON number out of range";
        return false;
      }
      out.val = *parsed;
    } else {
      const auto parsed = parseStrictInt64(token);
      if (!parsed) {
        err = "JSON number out of range";
        return false;
      }
      out.val = *parsed;
    }
    return true;
  }

  bool parseObject(JsonNode &out, int depth, std::string &err) {
    ++pos_; // consume '{'
    JsonObject obj;
    skipWs();
    if (pos_ < s_.size() && s_[pos_] == '}') {
      ++pos_;
      out.val = std::move(obj);
      return true;
    }
    for (;;) {
      std::string key;
      if (!parseString(key, err)) return false;
      skipWs();
      if (pos_ >= s_.size() || s_[pos_] != ':') {
        err = "expected ':' after JSON object key";
        return false;
      }
      ++pos_;
      JsonNode child;
      if (!parseValue(child, depth + 1, err)) return false;
      obj.emplace_back(std::move(key), std::move(child));
      skipWs();
      if (pos_ >= s_.size()) {
        err = "unterminated JSON object";
        return false;
      }
      if (s_[pos_] == '}') {
        ++pos_;
        out.val = std::move(obj);
        return true;
      }
      if (s_[pos_] != ',') {
        err = "expected ',' or '}' in JSON object";
        return false;
      }
      ++pos_;
      skipWs();
      if (pos_ < s_.size() && s_[pos_] == '}') {
        err = "trailing comma not allowed in JSON object";
        return false;
      }
    }
  }

  bool parseArray(JsonNode &out, int depth, std::string &err) {
    ++pos_; // consume '['
    JsonArray arr;
    skipWs();
    if (pos_ < s_.size() && s_[pos_] == ']') {
      ++pos_;
      out.val = std::move(arr);
      return true;
    }
    for (;;) {
      JsonNode child;
      if (!parseValue(child, depth + 1, err)) return false;
      arr.push_back(std::move(child));
      skipWs();
      if (pos_ >= s_.size()) {
        err = "unterminated JSON array";
        return false;
      }
      if (s_[pos_] == ']') {
        ++pos_;
        out.val = std::move(arr);
        return true;
      }
      if (s_[pos_] != ',') {
        err = "expected ',' or ']' in JSON array";
        return false;
      }
      ++pos_;
      skipWs();
      if (pos_ < s_.size() && s_[pos_] == ']') {
        err = "trailing comma not allowed in JSON array";
        return false;
      }
    }
  }

  bool parseValue(JsonNode &out, int depth, std::string &err) {
    if (depth > kDialectManifestMaxNestingDepth) {
      err = "JSON nesting depth limit (32) exceeded";
      return false;
    }
    skipWs();
    if (pos_ >= s_.size()) {
      err = "unexpected end of JSON input";
      return false;
    }
    const char c = s_[pos_];
    if (c == '"') {
      std::string str;
      if (!parseString(str, err)) return false;
      out.val = std::move(str);
      return true;
    }
    if (c == '{') return parseObject(out, depth, err);
    if (c == '[') return parseArray(out, depth, err);
    if (s_.substr(pos_, 4) == "true") {
      pos_ += 4;
      out.val = true;
      return true;
    }
    if (s_.substr(pos_, 5) == "false") {
      pos_ += 5;
      out.val = false;
      return true;
    }
    if (s_.substr(pos_, 4) == "null") {
      pos_ += 4;
      out.val = nullptr;
      return true;
    }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
      return parseNumber(out, err);
    }
    err = std::string("unexpected character '") + c + "' in JSON";
    return false;
  }

  std::string_view s_;
  std::size_t pos_ = 0;
};

bool readOptionalBool(const JsonNode &obj,
                      std::string_view key,
                      bool &target,
                      std::string &err) {
  const auto *n = obj.find(key);
  if (!n) return true;
  if (const auto *b = n->asBool()) {
    target = *b;
    return true;
  }
  err = "field '" + std::string(key) + "' must be a boolean";
  return false;
}

bool readOptionalOptBool(const JsonNode &obj,
                         std::string_view key,
                         std::optional<bool> &target,
                         std::string &err) {
  const auto *n = obj.find(key);
  if (!n) return true;
  if (const auto *b = n->asBool()) {
    target = *b;
    return true;
  }
  err = "field '" + std::string(key) + "' must be a boolean";
  return false;
}

bool readOptionalString(const JsonNode &obj,
                        std::string_view key,
                        std::string &target,
                        std::string &err) {
  const auto *n = obj.find(key);
  if (!n) return true;
  if (const auto *s = n->asString()) {
    target = *s;
    return true;
  }
  err = "field '" + std::string(key) + "' must be a string";
  return false;
}

bool readPairList(const JsonNode &node,
                  std::string_view fieldName,
                  std::vector<std::pair<std::string, std::string>> &out,
                  std::string &err) {
  if (const auto *obj = node.asObject()) {
    for (const auto &kv : *obj) {
      const auto *s = kv.second.asString();
      if (!s) {
        err = "field '" + std::string(fieldName) + "' entries must map strings to strings";
        return false;
      }
      if (kv.first.empty() || s->empty()) {
        err = "field '" + std::string(fieldName) + "' keys and values must be non-empty";
        return false;
      }
      out.emplace_back(kv.first, *s);
    }
    return true;
  }
  if (const auto *arr = node.asArray()) {
    for (const auto &el : *arr) {
      if (!el.asObject()) {
        err = "field '" + std::string(fieldName) + "' array entries must be objects";
        return false;
      }
      const JsonNode *srcNode = el.find("source");
      if (!srcNode) srcNode = el.find("from");
      if (!srcNode) srcNode = el.find("rawType");
      if (!srcNode) srcNode = el.find("sourceFn");
      const JsonNode *dstNode = el.find("target");
      if (!dstNode) dstNode = el.find("to");
      if (!dstNode) dstNode = el.find("targetType");
      if (!dstNode) dstNode = el.find("targetFn");
      if (!srcNode || !srcNode->asString() || srcNode->asString()->empty() ||
          !dstNode || !dstNode->asString() || dstNode->asString()->empty()) {
        err = "field '" + std::string(fieldName) + "' entries require non-empty source/target strings";
        return false;
      }
      out.emplace_back(*srcNode->asString(), *dstNode->asString());
    }
    return true;
  }
  err = "field '" + std::string(fieldName) + "' must be an object or array of pairs";
  return false;
}

bool parseQuoteStyle(std::string_view text, IdentifierQuoteStyle &out) {
  const std::string low = lowerAscii(trimAscii(text));
  if (low == "double" || low == "doublequote" || low == "double_quote" || low == "\"") {
    out = IdentifierQuoteStyle::DoubleQuote;
    return true;
  }
  if (low == "backtick" || low == "back_tick" || low == "`") {
    out = IdentifierQuoteStyle::Backtick;
    return true;
  }
  if (low == "bracket" || low == "brackets" || low == "[]") {
    out = IdentifierQuoteStyle::Bracket;
    return true;
  }
  return false;
}

std::string quoteWithStyle(IdentifierQuoteStyle style, std::string_view ident) {
  std::string out;
  out.reserve(ident.size() + 4);
  switch (style) {
  case IdentifierQuoteStyle::DoubleQuote:
    out.push_back('"');
    for (const char ch : ident) {
      if (ch == '"') out.push_back('"');
      out.push_back(ch);
    }
    out.push_back('"');
    break;
  case IdentifierQuoteStyle::Backtick:
    out.push_back('`');
    for (const char ch : ident) {
      if (ch == '`') out.push_back('`');
      out.push_back(ch);
    }
    out.push_back('`');
    break;
  case IdentifierQuoteStyle::Bracket:
    out.push_back('[');
    for (const char ch : ident) {
      if (ch == ']') out.push_back(']');
      out.push_back(ch);
    }
    out.push_back(']');
    break;
  }
  return out;
}

bool containsCaseInsensitive(const std::vector<std::string> &vec, std::string_view value) {
  const std::string target = upperAscii(value);
  for (const auto &item : vec) {
    if (upperAscii(item) == target) return true;
  }
  return false;
}

} // namespace

bool parseDialectManifestJson(std::string_view json,
                              DialectManifest &out,
                              std::string *errorOut) {
  auto fail = [&](std::string msg) {
    if (errorOut) *errorOut = std::move(msg);
    return false;
  };

  if (json.size() > kDialectManifestMaxBytes) {
    return fail("manifest JSON exceeds maximum size of 256 KB");
  }

  JsonNode root;
  std::string err;
  StrictJsonParser parser(json);
  if (!parser.parseRoot(root, err)) {
    return fail(err);
  }
  if (!root.asObject()) {
    return fail("dialect manifest root must be a JSON object");
  }

  DialectManifest parsed;

  if (!readOptionalString(root, "id", parsed.id, err)) return fail(err);
  parsed.id = trimAscii(parsed.id);
  if (parsed.id.empty()) {
    return fail("dialect manifest requires non-empty 'id'");
  }

  if (!readOptionalString(root, "displayName", parsed.displayName, err)) return fail(err);
  if (parsed.displayName.empty()) {
    parsed.displayName = parsed.id;
  }

  if (!readOptionalString(root, "baseDialect", parsed.baseDialect, err)) return fail(err);
  parsed.baseDialect = trimAscii(parsed.baseDialect);
  if (parsed.baseDialect.empty()) {
    return fail("dialect manifest requires non-empty 'baseDialect'");
  }

  const auto baseProfOpt = parseDialectProfile(parsed.baseDialect);
  if (!baseProfOpt) {
    return fail("unknown 'baseDialect': " + parsed.baseDialect);
  }
  parsed.baseProfile = *baseProfOpt;

  if (!readOptionalString(root, "extension", parsed.extension, err)) return fail(err);
  parsed.extension = trimAscii(parsed.extension);
  if (!parsed.extension.empty()) {
    if (const auto extProf = parseDialectProfile(parsed.extension)) {
      parsed.baseProfile = *extProf;
    }
  }

  parsed.quoteStyle = buildBuiltinDialectSpec(parsed.baseProfile).quoteStyle;
  if (const auto *qsNode = root.find("quoteStyle")) {
    if (!qsNode->asString()) {
      return fail("field 'quoteStyle' must be a string");
    }
    if (!parseQuoteStyle(*qsNode->asString(), parsed.quoteStyle)) {
      return fail("unknown 'quoteStyle': " + *qsNode->asString() +
                  " (expected 'double', 'backtick', or 'bracket')");
    }
  }

  if (!readOptionalBool(root, "dollarQuoting", parsed.dollarQuoting, err)) return fail(err);
  if (!readOptionalBool(root, "nestedComments", parsed.nestedComments, err)) return fail(err);
  if (!readOptionalBool(root, "hashComments", parsed.hashComments, err)) return fail(err);

  if (const auto *kwNode = root.find("keywords")) {
    const auto *arr = kwNode->asArray();
    if (!arr) return fail("field 'keywords' must be an array of strings");
    parsed.keywords.reserve(arr->size());
    for (const auto &el : *arr) {
      const auto *s = el.asString();
      if (!s || s->empty()) {
        return fail("field 'keywords' entries must be non-empty strings");
      }
      parsed.keywords.push_back(*s);
    }
  }

  if (const auto *fnNode = root.find("builtinFunctions")) {
    const auto *arr = fnNode->asArray();
    if (!arr) return fail("field 'builtinFunctions' must be an array of objects");
    parsed.builtinFunctions.reserve(arr->size());
    for (const auto &el : *arr) {
      if (!el.asObject()) {
        return fail("field 'builtinFunctions' entries must be objects");
      }
      DialectManifestFunction fn;
      if (!readOptionalString(el, "name", fn.name, err)) return fail(err);
      fn.name = trimAscii(fn.name);
      if (fn.name.empty()) {
        return fail("builtinFunctions entry requires non-empty 'name'");
      }
      if (!readOptionalString(el, "signature", fn.signature, err)) return fail(err);
      if (!readOptionalString(el, "returnType", fn.returnType, err)) return fail(err);
      if (!readOptionalString(el, "doc", fn.doc, err)) return fail(err);
      parsed.builtinFunctions.push_back(std::move(fn));
    }
  }

  if (const auto *taNode = root.find("typeAliases")) {
    if (!readPairList(*taNode, "typeAliases", parsed.typeAliases, err)) {
      return fail(err);
    }
  }

  if (const auto *sfNode = root.find("scalarFunctionRewrites")) {
    if (!readPairList(*sfNode, "scalarFunctionRewrites", parsed.scalarFunctionRewrites, err)) {
      return fail(err);
    }
  }

  if (const auto *capNode = root.find("capabilityOverrides")) {
    if (!capNode->asObject()) {
      return fail("field 'capabilityOverrides' must be an object");
    }
    auto &caps = parsed.capabilityOverrides;
    if (!readOptionalOptBool(*capNode, "supportsCtes", caps.supportsCtes, err)) return fail(err);
    if (!readOptionalOptBool(*capNode, "supportsWindowFunctions", caps.supportsWindowFunctions, err)) return fail(err);
    if (!readOptionalOptBool(*capNode, "supportsReturning", caps.supportsReturning, err)) return fail(err);
    if (!readOptionalOptBool(*capNode, "supportsGroupingSets", caps.supportsGroupingSets, err)) return fail(err);
    if (!readOptionalOptBool(*capNode, "supportsLateral", caps.supportsLateral, err)) return fail(err);
  }

  out = std::move(parsed);
  return true;
}

DialectPlugin dialectManifestToPlugin(const DialectManifest &manifest) {
  DialectPlugin plugin;
  plugin.id = manifest.id;
  plugin.profile = manifest.baseProfile;

  plugin.spec = buildBuiltinDialectSpec(manifest.baseProfile);
  plugin.spec.profile = manifest.baseProfile;
  plugin.spec.canonicalName = internStableString(
      manifest.displayName.empty() ? manifest.id : manifest.displayName);
  plugin.spec.engineFamily = internStableString(lowerAscii(manifest.id));
  plugin.spec.quoteStyle = manifest.quoteStyle;

  const auto &caps = manifest.capabilityOverrides;
  if (caps.supportsReturning.has_value()) {
    plugin.spec.supportsReturning = *caps.supportsReturning;
  }
  if (caps.supportsGroupingSets.has_value()) {
    plugin.spec.supportsGroupingSets = *caps.supportsGroupingSets;
  }
  if (caps.supportsLateral.has_value()) {
    plugin.spec.supportsLateral = *caps.supportsLateral;
  }
  if (caps.supportsCtes.has_value() && !*caps.supportsCtes) {
    plugin.spec.supportsRecursiveKeyword = false;
    plugin.spec.supportsCteMaterializedHint = false;
  }

  // Identifier quoting hook
  const IdentifierQuoteStyle quoteStyle = manifest.quoteStyle;
  plugin.quoteIdentifier = [quoteStyle](std::string_view ident) -> std::optional<std::string> {
    return quoteWithStyle(quoteStyle, ident);
  };

  // Cast type alias hook
  if (!manifest.typeAliases.empty()) {
    auto aliasMap = std::make_shared<std::unordered_map<std::string, std::string>>();
    aliasMap->reserve(manifest.typeAliases.size());
    for (const auto &[rawType, targetType] : manifest.typeAliases) {
      (*aliasMap)[upperAscii(trimAscii(rawType))] = targetType;
    }
    plugin.mapCastType = [aliasMap](std::string_view rawType) -> std::optional<std::string> {
      const std::string upper = upperAscii(trimAscii(rawType));
      if (const auto it = aliasMap->find(upper); it != aliasMap->end()) {
        return it->second;
      }
      const std::size_t lp = upper.find('(');
      if (lp != std::string::npos) {
        const std::string base = trimAscii(std::string_view(upper).substr(0, lp));
        const std::string args = trimAscii(std::string_view(upper).substr(lp));
        if (const auto it = aliasMap->find(base); it != aliasMap->end()) {
          if (it->second.find('(') != std::string::npos) return it->second;
          return it->second + args;
        }
      }
      return std::nullopt;
    };
  }

  // Scalar function rewrite hook
  if (!manifest.scalarFunctionRewrites.empty()) {
    auto fnMap = std::make_shared<std::unordered_map<std::string, std::string>>();
    fnMap->reserve(manifest.scalarFunctionRewrites.size());
    for (const auto &[srcFn, dstFn] : manifest.scalarFunctionRewrites) {
      (*fnMap)[upperAscii(trimAscii(srcFn))] = dstFn;
    }
    plugin.mapScalarFunction = [fnMap](std::string_view rawFn) -> std::optional<std::string> {
      const std::string upper = upperAscii(trimAscii(rawFn));
      if (const auto it = fnMap->find(upper); it != fnMap->end()) {
        return it->second;
      }
      return std::nullopt;
    };
  }

  // Completion pack populated from built-in base + manifest entries
  plugin.completionPack = builtinDialectCompletionPack(manifest.baseProfile);
  if (manifest.quoteStyle == IdentifierQuoteStyle::Backtick) {
    plugin.completionPack.traits.supportsBacktickQuotes = true;
  } else if (manifest.quoteStyle == IdentifierQuoteStyle::Bracket) {
    plugin.completionPack.traits.supportsBracketQuotes = true;
  }

  const std::string labelPrefix = manifest.displayName.empty() ? manifest.id : manifest.displayName;
  for (const auto &kw : manifest.keywords) {
    if (!containsCaseInsensitive(plugin.completionPack.generalKeywords, kw)) {
      plugin.completionPack.generalKeywords.push_back(kw);
    }
    DialectCompletionEntry entry;
    entry.label = kw;
    entry.insertText = kw;
    entry.detail = labelPrefix + " keyword";
    entry.kind = DialectCompletionKind::Keyword;
    entry.sites = DialectCompletionSite::Any;
    entry.priority = 110;
    plugin.completionPack.entries.push_back(std::move(entry));
  }

  for (const auto &fn : manifest.builtinFunctions) {
    DialectCompletionEntry entry;
    entry.label = fn.name;
    entry.insertText = fn.name + "()";
    std::string detail;
    if (!fn.signature.empty()) detail = fn.signature;
    if (!fn.returnType.empty()) {
      if (!detail.empty()) detail += " -> ";
      detail += fn.returnType;
    }
    if (!fn.doc.empty()) {
      if (!detail.empty()) detail += " - ";
      detail += fn.doc;
    }
    if (detail.empty()) detail = labelPrefix + " function";
    entry.detail = std::move(detail);
    entry.kind = DialectCompletionKind::Function;
    entry.sites = DialectCompletionSite::Expression;
    entry.priority = 115;
    entry.cursorOffset = fn.name.size() + 1;
    plugin.completionPack.entries.push_back(std::move(entry));
  }

  for (const auto &[rawType, targetType] : manifest.typeAliases) {
    (void)targetType;
    if (!containsCaseInsensitive(plugin.completionPack.dataTypes, rawType)) {
      plugin.completionPack.dataTypes.push_back(rawType);
    }
  }

  return plugin;
}

bool registerDialectManifestJson(std::string_view json,
                                 std::string *registeredIdOut,
                                 std::string *errorOut) {
  DialectManifest manifest;
  if (!parseDialectManifestJson(json, manifest, errorOut)) {
    return false;
  }
  DialectPlugin plugin = dialectManifestToPlugin(manifest);
  const std::string id = plugin.id;
  if (!DialectRegistry::instance().registerPlugin(std::move(plugin))) {
    if (errorOut) *errorOut = "failed to register dialect plugin '" + id + "'";
    return false;
  }
  if (registeredIdOut) *registeredIdOut = id;
  return true;
}

} // namespace quesail::sql::compiler
