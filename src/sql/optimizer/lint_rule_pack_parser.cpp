#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/lint_custom_rules.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
#include "regex_cache.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

std::string lowerAscii(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

std::string trimAscii(std::string_view sv) {
  std::size_t b = 0, e = sv.size();
  while (b < e && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n')) ++b;
  while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\r' || sv[e - 1] == '\n')) --e;
  return std::string(sv.substr(b, e - b));
}

struct Node;
using Array = std::vector<Node>;
using Object = std::vector<std::pair<std::string, Node>>;

struct Node {
  std::variant<std::nullptr_t, bool, std::int64_t, std::string, Array, Object> val = nullptr;

  bool isNull() const { return std::holds_alternative<std::nullptr_t>(val); }
  const bool *asBool() const { return std::get_if<bool>(&val); }
  const std::int64_t *asInt() const { return std::get_if<std::int64_t>(&val); }
  const std::string *asString() const { return std::get_if<std::string>(&val); }
  const Array *asArray() const { return std::get_if<Array>(&val); }
  const Object *asObject() const { return std::get_if<Object>(&val); }

  const Node *find(std::string_view key) const {
    const auto *obj = asObject();
    if (!obj) return nullptr;
    for (const auto &kv : *obj) {
      if (kv.first == key) return &kv.second;
    }
    return nullptr;
  }
};

// ---------------- Minimal JSON parser ----------------
class JsonParser {
public:
  explicit JsonParser(std::string_view s) : s_(s) {}

  bool parseRoot(Node &out, std::string &err) {
    skipWs();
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

  bool consume(char c) {
    skipWs();
    if (pos_ < s_.size() && s_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  static void appendUtf8(std::uint32_t cp, std::string &out) {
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
    if (!consume('"')) {
      err = "expected JSON string";
      return false;
    }
    out.clear();
    while (pos_ < s_.size()) {
      const char c = s_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= s_.size()) {
          err = "unterminated JSON escape sequence";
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
            err = "invalid \\u escape in JSON string";
            return false;
          }
          if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 2 <= s_.size() &&
              s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
            pos_ += 2;
            std::uint32_t lo = 0;
            if (!parseHex4(lo) || lo < 0xDC00 || lo > 0xDFFF) {
              err = "invalid UTF-16 surrogate pair in JSON string";
              return false;
            }
            cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
          }
          appendUtf8(cp, out);
          break;
        }
        default: out.push_back(esc); break;
        }
      } else {
        out.push_back(c);
      }
    }
    err = "unterminated JSON string";
    return false;
  }

  bool parseValue(Node &out, int depth, std::string &err) {
    if (depth > 32) {
      err = "JSON nesting depth limit exceeded";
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
    if (c == '{') {
      ++pos_;
      Object obj;
      if (consume('}')) {
        out.val = std::move(obj);
        return true;
      }
      for (;;) {
        std::string key;
        if (!parseString(key, err)) return false;
        if (!consume(':')) {
          err = "expected ':' after JSON object key";
          return false;
        }
        Node child;
        if (!parseValue(child, depth + 1, err)) return false;
        obj.emplace_back(std::move(key), std::move(child));
        if (consume('}')) {
          out.val = std::move(obj);
          return true;
        }
        if (!consume(',')) {
          err = "expected ',' or '}' in JSON object";
          return false;
        }
      }
    }
    if (c == '[') {
      ++pos_;
      Array arr;
      if (consume(']')) {
        out.val = std::move(arr);
        return true;
      }
      for (;;) {
        Node child;
        if (!parseValue(child, depth + 1, err)) return false;
        arr.push_back(std::move(child));
        if (consume(']')) {
          out.val = std::move(arr);
          return true;
        }
        if (!consume(',')) {
          err = "expected ',' or ']' in JSON array";
          return false;
        }
      }
    }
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
      const std::size_t start = pos_;
      if (s_[pos_] == '-') ++pos_;
      if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        err = "invalid JSON number";
        return false;
      }
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
      bool isFloat = false;
      if (pos_ < s_.size() && s_[pos_] == '.') {
        isFloat = true;
        ++pos_;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
      }
      if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
        isFloat = true;
        ++pos_;
        if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
      }
      const std::string numStr(s_.substr(start, pos_ - start));
      if (isFloat) {
        out.val = numStr;
      } else {
        const auto parsed = compiler::parseStrictInt64(numStr);
        if (!parsed) {
          err = "JSON integer out of range";
          return false;
        }
        out.val = *parsed;
      }
      return true;
    }
    err = std::string("unexpected token in JSON near '") + c + "'";
    return false;
  }

  std::string_view s_;
  std::size_t pos_ = 0;
};

// ---------------- Minimal YAML subset parser ----------------
struct YamlLine {
  int indent = 0;
  std::string text; // stripped leading spaces & trailing comments/CR
  int lineNo = 0;
};

std::string stripYamlComment(std::string_view raw) {
  bool inSingle = false, inDouble = false;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (c == '\\' && inDouble && i + 1 < raw.size()) {
      ++i;
      continue;
    }
    if (c == '\'' && !inDouble) inSingle = !inSingle;
    else if (c == '"' && !inSingle) inDouble = !inDouble;
    else if (c == '#' && !inSingle && !inDouble) {
      if (i == 0 || raw[i - 1] == ' ' || raw[i - 1] == '\t') {
        return trimAscii(raw.substr(0, i));
      }
    }
  }
  return trimAscii(raw);
}

std::vector<YamlLine> tokenizeYamlLines(std::string_view src) {
  std::vector<YamlLine> lines;
  std::size_t pos = 0;
  int lineNo = 0;
  while (pos < src.size()) {
    ++lineNo;
    std::size_t eol = src.find('\n', pos);
    if (eol == std::string_view::npos) eol = src.size();
    std::string_view line = src.substr(pos, eol - pos);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    pos = (eol < src.size()) ? (eol + 1) : eol;

    int indent = 0;
    while (static_cast<std::size_t>(indent) < line.size() && line[indent] == ' ') ++indent;
    const std::string stripped = stripYamlComment(line.substr(indent));
    if (stripped.empty() || stripped == "---" || stripped == "...") continue;
    lines.push_back({indent, stripped, lineNo});
  }
  return lines;
}

bool parseFlowScalar(std::string_view raw, Node &out, std::string &err);

std::vector<std::string_view> splitFlowItems(std::string_view inner) {
  std::vector<std::string_view> parts;
  bool inSingle = false, inDouble = false;
  int bracketDepth = 0, braceDepth = 0;
  std::size_t start = 0;
  for (std::size_t i = 0; i < inner.size(); ++i) {
    const char c = inner[i];
    if (c == '\\' && inDouble && i + 1 < inner.size()) {
      ++i;
      continue;
    }
    if (c == '\'' && !inDouble) inSingle = !inSingle;
    else if (c == '"' && !inSingle) inDouble = !inDouble;
    else if (!inSingle && !inDouble) {
      if (c == '[') ++bracketDepth;
      else if (c == ']' && bracketDepth > 0) --bracketDepth;
      else if (c == '{') ++braceDepth;
      else if (c == '}' && braceDepth > 0) --braceDepth;
      else if (c == ',' && bracketDepth == 0 && braceDepth == 0) {
        parts.push_back(inner.substr(start, i - start));
        start = i + 1;
      }
    }
  }
  parts.push_back(inner.substr(start));
  return parts;
}

std::optional<std::size_t> findYamlKeyColon(std::string_view text) {
  bool inSingle = false, inDouble = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '\\' && inDouble && i + 1 < text.size()) {
      ++i;
      continue;
    }
    if (c == '\'' && !inDouble) inSingle = !inSingle;
    else if (c == '"' && !inSingle) inDouble = !inDouble;
    else if (c == ':' && !inSingle && !inDouble) {
      if (i + 1 == text.size() || text[i + 1] == ' ' || text[i + 1] == '\t') {
        return i;
      }
    }
  }
  return std::nullopt;
}

std::string unquoteYamlKey(std::string_view k) {
  const std::string t = trimAscii(k);
  if (t.size() >= 2 && ((t.front() == '"' && t.back() == '"') ||
                        (t.front() == '\'' && t.back() == '\''))) {
    return t.substr(1, t.size() - 2);
  }
  return t;
}

bool parseFlowScalar(std::string_view raw, Node &out, std::string &err) {
  const std::string t = trimAscii(raw);
  if (t.empty()) {
    out.val = nullptr;
    return true;
  }
  if (t.front() == '"' && t.size() >= 2 && t.back() == '"') {
    JsonParser jp(t);
    return jp.parseRoot(out, err);
  }
  if (t.front() == '\'' && t.size() >= 2 && t.back() == '\'') {
    std::string str;
    for (std::size_t i = 1; i + 1 < t.size(); ++i) {
      if (t[i] == '\'' && i + 2 < t.size() && t[i + 1] == '\'') {
        str.push_back('\'');
        ++i;
      } else {
        str.push_back(t[i]);
      }
    }
    out.val = std::move(str);
    return true;
  }
  if (t.front() == '[' && t.back() == ']') {
    Array arr;
    const std::string inner = trimAscii(std::string_view(t).substr(1, t.size() - 2));
    if (!inner.empty()) {
      for (const auto part : splitFlowItems(inner)) {
        Node item;
        if (!parseFlowScalar(part, item, err)) return false;
        arr.push_back(std::move(item));
      }
    }
    out.val = std::move(arr);
    return true;
  }
  if (t.front() == '{' && t.back() == '}') {
    Object obj;
    const std::string inner = trimAscii(std::string_view(t).substr(1, t.size() - 2));
    if (!inner.empty()) {
      for (const auto part : splitFlowItems(inner)) {
        const auto colon = findYamlKeyColon(part);
        if (!colon) {
          err = "invalid inline YAML mapping entry";
          return false;
        }
        const std::string key = unquoteYamlKey(part.substr(0, *colon));
        Node val;
        if (!parseFlowScalar(part.substr(*colon + 1), val, err)) return false;
        obj.emplace_back(key, std::move(val));
      }
    }
    out.val = std::move(obj);
    return true;
  }
  const std::string low = lowerAscii(t);
  if (low == "true" || low == "yes") {
    out.val = true;
    return true;
  }
  if (low == "false" || low == "no") {
    out.val = false;
    return true;
  }
  if (low == "null" || low == "~") {
    out.val = nullptr;
    return true;
  }
  bool allDigits = true;
  std::size_t start = (t[0] == '-' || t[0] == '+') ? 1 : 0;
  if (start >= t.size()) allDigits = false;
  for (std::size_t i = start; i < t.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(t[i]))) {
      allDigits = false;
      break;
    }
  }
  if (allDigits) {
    if (const auto parsed = compiler::parseStrictInt64(t)) {
      out.val = *parsed;
      return true;
    }
  }
  out.val = t;
  return true;
}

class YamlParser {
public:
  explicit YamlParser(std::vector<YamlLine> lines) : lines_(std::move(lines)) {}

  bool parseRoot(Node &out, std::string &err) {
    if (lines_.empty()) {
      out.val = Object{};
      return true;
    }
    return parseBlock(lines_[0].indent, 0, out, err);
  }

private:
  bool parseBlock(int expectedIndent, int depth, Node &out, std::string &err) {
    if (depth > 32) {
      err = "YAML nesting depth limit exceeded";
      return false;
    }
    if (idx_ >= lines_.size() || lines_[idx_].indent < expectedIndent) {
      out.val = nullptr;
      return true;
    }
    if (lines_[idx_].text == "-" || lines_[idx_].text.rfind("- ", 0) == 0) {
      return parseSequence(lines_[idx_].indent, depth, out, err);
    }
    return parseMapping(lines_[idx_].indent, depth, out, err);
  }

  bool parseSequence(int seqIndent, int depth, Node &out, std::string &err) {
    Array arr;
    while (idx_ < lines_.size() && lines_[idx_].indent == seqIndent) {
      const auto &cur = lines_[idx_];
      if (!(cur.text == "-" || cur.text.rfind("- ", 0) == 0)) break;
      const std::string afterDash = cur.text.size() > 1 ? trimAscii(std::string_view(cur.text).substr(1)) : "";
      ++idx_;
      Node item;
      if (afterDash.empty()) {
        if (idx_ < lines_.size() && lines_[idx_].indent > seqIndent) {
          if (!parseBlock(lines_[idx_].indent, depth + 1, item, err)) return false;
        } else {
          item.val = nullptr;
        }
      } else if (const auto colon = findYamlKeyColon(afterDash)) {
        Object obj;
        const std::string firstKey = unquoteYamlKey(std::string_view(afterDash).substr(0, *colon));
        const std::string firstValRaw = trimAscii(std::string_view(afterDash).substr(*colon + 1));
        Node firstVal;
        if (firstValRaw.empty()) {
          if (idx_ < lines_.size() && lines_[idx_].indent > seqIndent) {
            if (!parseBlock(lines_[idx_].indent, depth + 1, firstVal, err)) return false;
          }
        } else {
          if (!parseFlowScalar(firstValRaw, firstVal, err)) return false;
        }
        obj.emplace_back(firstKey, std::move(firstVal));
        if (idx_ < lines_.size() && lines_[idx_].indent > seqIndent) {
          const int childIndent = lines_[idx_].indent;
          Node rest;
          if (!parseMapping(childIndent, depth + 1, rest, err)) return false;
          if (const auto *restObj = rest.asObject()) {
            for (const auto &kv : *restObj) obj.push_back(kv);
          }
        }
        item.val = std::move(obj);
      } else {
        if (!parseFlowScalar(afterDash, item, err)) return false;
      }
      arr.push_back(std::move(item));
    }
    out.val = std::move(arr);
    return true;
  }

  bool parseMapping(int mapIndent, int depth, Node &out, std::string &err) {
    Object obj;
    while (idx_ < lines_.size() && lines_[idx_].indent == mapIndent) {
      const auto &cur = lines_[idx_];
      if (cur.text == "-" || cur.text.rfind("- ", 0) == 0) break;
      const auto colon = findYamlKeyColon(cur.text);
      if (!colon) {
        err = "line " + std::to_string(cur.lineNo) + ": expected 'key: value' in YAML mapping";
        return false;
      }
      const std::string key = unquoteYamlKey(std::string_view(cur.text).substr(0, *colon));
      const std::string valRaw = trimAscii(std::string_view(cur.text).substr(*colon + 1));
      ++idx_;
      Node val;
      if (valRaw.empty()) {
        if (idx_ < lines_.size() && lines_[idx_].indent > mapIndent) {
          if (!parseBlock(lines_[idx_].indent, depth + 1, val, err)) return false;
        } else if (idx_ < lines_.size() && lines_[idx_].indent == mapIndent &&
                   (lines_[idx_].text == "-" || lines_[idx_].text.rfind("- ", 0) == 0)) {
          if (!parseSequence(mapIndent, depth + 1, val, err)) return false;
        }
      } else {
        if (!parseFlowScalar(valRaw, val, err)) return false;
      }
      obj.emplace_back(key, std::move(val));
    }
    out.val = std::move(obj);
    return true;
  }

  std::vector<YamlLine> lines_;
  std::size_t idx_ = 0;
};

// ---------------- DOM -> LintOptions ----------------
std::optional<LintSeverity> parseSeverity(std::string_view text) {
  const std::string low = lowerAscii(std::string(text));
  if (low == "off" || low == "none" || low == "disabled" || low == "false") return LintSeverity::Off;
  if (low == "hint") return LintSeverity::Hint;
  if (low == "info" || low == "information") return LintSeverity::Info;
  if (low == "warn" || low == "warning") return LintSeverity::Warning;
  if (low == "error" || low == "err" || low == "block") return LintSeverity::Error;
  return std::nullopt;
}

std::optional<CustomLintMatchKind> parseMatchKind(std::string_view text) {
  const std::string low = lowerAscii(std::string(text));
  if (low == "cst_node" || low == "cstnode" || low == "cst" || low == "node") {
    return CustomLintMatchKind::CstNode;
  }
  if (low == "banned_function" || low == "bannedfunction" || low == "function") {
    return CustomLintMatchKind::BannedFunction;
  }
  if (low == "banned_keyword" || low == "bannedkeyword" || low == "keyword") {
    return CustomLintMatchKind::BannedKeyword;
  }
  if (low == "naming_convention" || low == "namingconvention" || low == "naming") {
    return CustomLintMatchKind::NamingConvention;
  }
  if (low == "require_table_comment" || low == "requiretablecomment" ||
      low == "table_comment" || low == "comment") {
    return CustomLintMatchKind::RequireTableComment;
  }
  return std::nullopt;
}

std::optional<CustomFixPosition> parseFixPosition(std::string_view text) {
  const std::string low = lowerAscii(std::string(text));
  if (low == "replace") return CustomFixPosition::Replace;
  if (low == "before") return CustomFixPosition::Before;
  if (low == "after") return CustomFixPosition::After;
  if (low == "append_statement" || low == "appendstatement" || low == "append") {
    return CustomFixPosition::AppendStatement;
  }
  return std::nullopt;
}

bool readStringList(const Node &node, std::vector<std::string> &out) {
  if (const auto *arr = node.asArray()) {
    for (const auto &el : *arr) {
      if (const auto *s = el.asString()) {
        if (!s->empty()) out.push_back(*s);
      } else {
        return false;
      }
    }
    return true;
  }
  if (const auto *s = node.asString()) {
    if (!s->empty()) out.push_back(*s);
    return true;
  }
  return false;
}

bool parseCustomRule(const Node &node, CustomLintRule &rule, std::string &err) {
  const auto *obj = node.asObject();
  if (!obj) {
    err = "customRules entries must be objects";
    return false;
  }
  const auto *idNode = node.find("id");
  if (!idNode || !idNode->asString() || idNode->asString()->empty()) {
    err = "custom rule requires non-empty 'id'";
    return false;
  }
  rule.id = *idNode->asString();
  if (const auto *n = node.find("code"); n && n->asString()) rule.code = *n->asString();
  if (const auto *n = node.find("title"); n && n->asString()) rule.title = *n->asString();
  if (const auto *n = node.find("description"); n && n->asString()) rule.description = *n->asString();
  if (const auto *n = node.find("message"); n && n->asString()) rule.message = *n->asString();
  if (const auto *n = node.find("enabled")) {
    if (!n->asBool()) {
      err = "custom rule '" + rule.id + "': 'enabled' must be a boolean";
      return false;
    }
    rule.enabled = *n->asBool();
  }
  if (const auto *n = node.find("severity")) {
    if (!n->asString()) {
      err = "custom rule '" + rule.id + "': 'severity' must be a string";
      return false;
    }
    const auto sev = parseSeverity(*n->asString());
    if (!sev) {
      err = "custom rule '" + rule.id + "': unknown severity '" + *n->asString() + "'";
      return false;
    }
    rule.severity = static_cast<int>(*sev);
  }
  if (const auto *n = node.find("dialects")) {
    if (!readStringList(*n, rule.dialects)) {
      err = "custom rule '" + rule.id + "': 'dialects' must be a string array";
      return false;
    }
  }

  const Node *matchNode = node.find("match");
  const Node *kindNode = node.find("kind");
  if (!kindNode) kindNode = node.find("matchKind");
  if (!kindNode && matchNode) kindNode = matchNode->find("kind");
  if (!kindNode && matchNode) kindNode = matchNode->find("type");
  if (kindNode && kindNode->asString()) {
    const auto mk = parseMatchKind(*kindNode->asString());
    if (!mk) {
      err = "custom rule '" + rule.id + "': unknown match kind '" + *kindNode->asString() + "'";
      return false;
    }
    rule.matchKind = *mk;
  } else if (node.find("functions") || (matchNode && matchNode->find("functions"))) {
    rule.matchKind = CustomLintMatchKind::BannedFunction;
  } else if (node.find("keywords") || (matchNode && matchNode->find("keywords"))) {
    rule.matchKind = CustomLintMatchKind::BannedKeyword;
  } else if (node.find("requiredPrefix") || node.find("caseStyle") ||
             (matchNode && (matchNode->find("requiredPrefix") || matchNode->find("caseStyle")))) {
    rule.matchKind = CustomLintMatchKind::NamingConvention;
  } else if (node.find("requireColumnComments") || (matchNode && matchNode->find("requireColumnComments"))) {
    rule.matchKind = CustomLintMatchKind::RequireTableComment;
  }

  const Node &src = (matchNode && matchNode->asObject()) ? *matchNode : node;
  auto lookup = [&](std::string_view k) -> const Node * {
    if (const auto *p = src.find(k)) return p;
    return node.find(k);
  };

  if (const auto *n = lookup("nodeKinds")) readStringList(*n, rule.nodeKinds);
  if (const auto *n = lookup("node_kinds")) readStringList(*n, rule.nodeKinds);
  if (const auto *n = lookup("textContains"); n && n->asString()) rule.textContains = *n->asString();
  if (const auto *n = lookup("text_contains"); n && n->asString()) rule.textContains = *n->asString();
  if (const auto *n = lookup("textRegex"); n && n->asString()) rule.textRegex = *n->asString();
  if (const auto *n = lookup("text_regex"); n && n->asString()) rule.textRegex = *n->asString();
  if (const auto *n = lookup("minChildren"); n && n->asInt() && *n->asInt() >= 0) {
    rule.minChildren = static_cast<std::size_t>(*n->asInt());
  }
  if (const auto *n = lookup("maxDepth"); n && n->asInt() && *n->asInt() >= 0) {
    rule.maxDepth = static_cast<std::size_t>(*n->asInt());
  }

  if (const auto *n = lookup("functions")) readStringList(*n, rule.functions);
  if (const auto *n = lookup("keywords")) readStringList(*n, rule.keywords);

  if (const auto *n = lookup("target"); n && n->asString()) rule.target = *n->asString();
  if (const auto *n = lookup("requiredPrefix"); n && n->asString()) rule.requiredPrefix = *n->asString();
  if (const auto *n = lookup("required_prefix"); n && n->asString()) rule.requiredPrefix = *n->asString();
  if (const auto *n = lookup("forbiddenPrefixes")) readStringList(*n, rule.forbiddenPrefixes);
  if (const auto *n = lookup("forbidden_prefixes")) readStringList(*n, rule.forbiddenPrefixes);
  if (const auto *n = lookup("regex"); n && n->asString()) rule.regex = *n->asString();
  if (const auto *n = lookup("caseStyle"); n && n->asString()) rule.caseStyle = *n->asString();
  if (const auto *n = lookup("case_style"); n && n->asString()) rule.caseStyle = *n->asString();
  if (const auto *n = lookup("maxLength"); n && n->asInt() && *n->asInt() >= 0) {
    rule.maxLength = static_cast<std::size_t>(*n->asInt());
  }
  if (const auto *n = lookup("max_length"); n && n->asInt() && *n->asInt() >= 0) {
    rule.maxLength = static_cast<std::size_t>(*n->asInt());
  }

  if (const auto *n = lookup("requireColumnComments"); n && n->asBool()) {
    rule.requireColumnComments = *n->asBool();
  }
  if (const auto *n = lookup("require_column_comments"); n && n->asBool()) {
    rule.requireColumnComments = *n->asBool();
  }

  // Validate regexes eagerly so config errors are caught up front.
  for (const std::string *rx : {&rule.textRegex, &rule.regex}) {
    if (!rx->empty()) {
      std::string rxErr;
      if (!getCachedRegex(*rx, std::regex::ECMAScript, &rxErr)) {
        err = "custom rule '" + rule.id + "': invalid regex '" + *rx + "': " + rxErr;
        return false;
      }
    }
  }

  const Node *qfNode = node.find("quickFix");
  if (!qfNode) qfNode = node.find("quick_fix");
  if (qfNode && qfNode->asObject()) {
    CustomLintQuickFixTemplate qf;
    if (const auto *n = qfNode->find("id"); n && n->asString()) qf.id = *n->asString();
    if (const auto *n = qfNode->find("title"); n && n->asString()) qf.title = *n->asString();
    if (const auto *n = qfNode->find("replacement"); n && n->asString()) qf.replacement = *n->asString();
    if (const auto *n = qfNode->find("isPreferred"); n && n->asBool()) qf.isPreferred = *n->asBool();
    if (const auto *n = qfNode->find("position"); n && n->asString()) {
      const auto pos = parseFixPosition(*n->asString());
      if (!pos) {
        err = "custom rule '" + rule.id + "': unknown quickFix position '" + *n->asString() + "'";
        return false;
      }
      qf.position = *pos;
    }
    if (qf.id.empty()) qf.id = "fix." + rule.id;
    rule.quickFix = std::move(qf);
  }
  return true;
}

bool applyRootToOptions(const Node &root, LintOptions &opts, std::string &err) {
  const auto *obj = root.asObject();
  if (!obj) {
    err = "expected object for SQL lint rule pack";
    return false;
  }
  for (const auto &[key, val] : *obj) {
    if (key == "enabled") {
      if (!val.asBool()) {
        err = "'enabled' must be a boolean";
        return false;
      }
      opts.enabled = *val.asBool();
    } else if (key == "respectInlineSuppressions" || key == "respect_inline_suppressions") {
      if (!val.asBool()) {
        err = "'respectInlineSuppressions' must be a boolean";
        return false;
      }
      opts.respectInlineSuppressions = *val.asBool();
    } else if (key == "maxDiagnostics" || key == "max_diagnostics") {
      if (!val.asInt() || *val.asInt() < 0) {
        err = "'maxDiagnostics' must be a non-negative integer";
        return false;
      }
      opts.maxDiagnostics = static_cast<std::size_t>(*val.asInt());
    } else if (key == "disabledRules" || key == "disabled_rules") {
      std::vector<std::string> list;
      if (!readStringList(val, list)) {
        err = "'disabledRules' must be a string array";
        return false;
      }
      for (const auto &r : list) opts.disabledRules.insert(r);
    } else if (key == "rules") {
      const auto *rulesObj = val.asObject();
      if (!rulesObj) {
        err = "'rules' must be a mapping of rule ID/code to severity";
        return false;
      }
      for (const auto &[rKey, rVal] : *rulesObj) {
        if (!rVal.asString()) {
          err = "'rules' entries must map rule ID/code strings to severity strings";
          return false;
        }
        const auto sev = parseSeverity(*rVal.asString());
        if (!sev) {
          err = "unknown lint severity '" + *rVal.asString() + "' for rule '" + rKey + "'";
          return false;
        }
        opts.ruleSeverities[rKey] = *sev;
      }
    } else if (key == "customRules" || key == "custom_rules") {
      const auto *arr = val.asArray();
      if (!arr) {
        err = "'customRules' must be an array";
        return false;
      }
      for (const auto &item : *arr) {
        CustomLintRule cr;
        if (!parseCustomRule(item, cr, err)) return false;
        opts.customRules.push_back(std::move(cr));
      }
    } else if (LintRuleRegistry::instance().findRule(key)) {
      if (!val.asString()) {
        err = "severity override for '" + key + "' must be a string";
        return false;
      }
      const auto sev = parseSeverity(*val.asString());
      if (!sev) {
        err = "unknown lint severity '" + *val.asString() + "' for rule '" + key + "'";
        return false;
      }
      opts.ruleSeverities[key] = *sev;
    }
  }
  return true;
}

bool looksLikeJson(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() &&
           (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n')) {
      ++i;
    }
    if (i < text.size() && text[i] == '#') {
      while (i < text.size() && text[i] != '\n') ++i;
      continue;
    }
    break;
  }
  return i < text.size() && text[i] == '{';
}

} // namespace

std::optional<LintOptions> parseLintRulePack(std::string_view text,
                                             std::string *errorOut) {
  std::string err;
  Node root;
  if (looksLikeJson(text)) {
    JsonParser parser(text);
    if (!parser.parseRoot(root, err)) {
      if (errorOut) *errorOut = std::move(err);
      return std::nullopt;
    }
  } else {
    YamlParser parser(tokenizeYamlLines(text));
    if (!parser.parseRoot(root, err)) {
      if (errorOut) *errorOut = std::move(err);
      return std::nullopt;
    }
  }
  LintOptions opts;
  if (!applyRootToOptions(root, opts, err)) {
    if (errorOut) *errorOut = std::move(err);
    return std::nullopt;
  }
  return opts;
}

} // namespace quesail::sql::optimizer
