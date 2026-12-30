#pragma once

#include "quesail/sql/compiler/number_parse.hpp"
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace quesail::sql::capi::json {

struct Value;
using Array = std::vector<Value>;
using Object = std::vector<std::pair<std::string, Value>>;

struct Value {
  using Storage = std::variant<std::nullptr_t, bool, double, std::string, Array, Object>;
  Storage data = nullptr;

  Value() = default;
  Value(std::nullptr_t) : data(nullptr) {}
  Value(bool b) : data(b) {}
  Value(int n) : data(static_cast<double>(n)) {}
  Value(std::size_t n) : data(static_cast<double>(n)) {}
  Value(std::int64_t n) : data(static_cast<double>(n)) {}
  Value(double d) : data(d) {}
  Value(const char *s) : data(std::string(s ? s : "")) {}
  Value(std::string s) : data(std::move(s)) {}
  Value(std::string_view s) : data(std::string(s)) {}
  Value(Array a) : data(std::move(a)) {}
  Value(Object o) : data(std::move(o)) {}

  static Value array() { return Value(Array{}); }
  static Value object() { return Value(Object{}); }

  bool isNull() const { return std::holds_alternative<std::nullptr_t>(data); }
  bool isBool() const { return std::holds_alternative<bool>(data); }
  bool isNumber() const { return std::holds_alternative<double>(data); }
  bool isString() const { return std::holds_alternative<std::string>(data); }
  bool isArray() const { return std::holds_alternative<Array>(data); }
  bool isObject() const { return std::holds_alternative<Object>(data); }

  const bool *asBool() const { return std::get_if<bool>(&data); }
  const double *asDouble() const { return std::get_if<double>(&data); }
  const std::string *asString() const { return std::get_if<std::string>(&data); }
  const Array *asArray() const { return std::get_if<Array>(&data); }
  const Object *asObject() const { return std::get_if<Object>(&data); }

  const Value *find(std::string_view key) const {
    const auto *obj = asObject();
    if (!obj) return nullptr;
    for (const auto &kv : *obj) {
      if (kv.first == key) return &kv.second;
    }
    return nullptr;
  }

  std::string getString(std::string_view key, std::string_view fallback = "") const {
    if (const auto *v = find(key)) {
      if (const auto *s = v->asString()) return *s;
    }
    return std::string(fallback);
  }

  bool getBool(std::string_view key, bool fallback = false) const {
    if (const auto *v = find(key)) {
      if (const auto *b = v->asBool()) return *b;
    }
    return fallback;
  }

  double getDouble(std::string_view key, double fallback = 0.0) const {
    if (const auto *v = find(key)) {
      if (const auto *d = v->asDouble()) return *d;
    }
    return fallback;
  }

  std::optional<std::int64_t> getInt(std::string_view key) const {
    if (const auto *v = find(key)) {
      if (const auto *d = v->asDouble()) return static_cast<std::int64_t>(*d);
    }
    return std::nullopt;
  }

  void set(std::string key, Value val) {
    auto &obj = std::get<Object>(data);
    for (auto &kv : obj) {
      if (kv.first == key) {
        kv.second = std::move(val);
        return;
      }
    }
    obj.emplace_back(std::move(key), std::move(val));
  }

  void push(Value val) { std::get<Array>(data).push_back(std::move(val)); }
};

class Parser {
public:
  explicit Parser(std::string_view s) : s_(s) {}

  bool parse(Value &out, std::string &err) {
    skipWs();
    if (!parseValue(out, 0, err)) return false;
    skipWs();
    if (pos_ != s_.size()) {
      err = "unexpected trailing content after JSON value";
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
          err = "unterminated escape sequence";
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
            err = "invalid \\u escape";
            return false;
          }
          if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 2 <= s_.size() &&
              s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
            pos_ += 2;
            std::uint32_t lo = 0;
            if (!parseHex4(lo) || lo < 0xDC00 || lo > 0xDFFF) {
              err = "invalid UTF-16 surrogate pair";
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

  bool parseValue(Value &out, int depth, std::string &err) {
    if (depth > 48) {
      err = "JSON nesting depth exceeded";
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
      out = std::move(str);
      return true;
    }
    if (c == '{') {
      ++pos_;
      out = Value::object();
      if (consume('}')) return true;
      for (;;) {
        std::string key;
        if (!parseString(key, err)) return false;
        if (!consume(':')) {
          err = "expected ':' in JSON object";
          return false;
        }
        Value child;
        if (!parseValue(child, depth + 1, err)) return false;
        out.set(std::move(key), std::move(child));
        if (consume('}')) return true;
        if (!consume(',')) {
          err = "expected ',' or '}' in JSON object";
          return false;
        }
      }
    }
    if (c == '[') {
      ++pos_;
      out = Value::array();
      if (consume(']')) return true;
      for (;;) {
        Value child;
        if (!parseValue(child, depth + 1, err)) return false;
        out.push(std::move(child));
        if (consume(']')) return true;
        if (!consume(',')) {
          err = "expected ',' or ']' in JSON array";
          return false;
        }
      }
    }
    if (s_.substr(pos_, 4) == "true") {
      pos_ += 4;
      out = true;
      return true;
    }
    if (s_.substr(pos_, 5) == "false") {
      pos_ += 5;
      out = false;
      return true;
    }
    if (s_.substr(pos_, 4) == "null") {
      pos_ += 4;
      out = nullptr;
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
      if (pos_ < s_.size() && s_[pos_] == '.') {
        ++pos_;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
      }
      if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
        ++pos_;
        if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
      }
      const auto parsed = compiler::parseStrictDouble(s_.substr(start, pos_ - start));
      if (!parsed) {
        err = "JSON number out of range";
        return false;
      }
      out = *parsed;
      return true;
    }
    err = std::string("unexpected JSON character '") + c + "'";
    return false;
  }

  std::string_view s_;
  std::size_t pos_ = 0;
};

inline void appendEscapedString(std::string_view s, std::string &out) {
  out.push_back('"');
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
        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
        out += buf;
      } else {
        out.push_back(static_cast<char>(c));
      }
      break;
    }
  }
  out.push_back('"');
}

inline void dumpValue(const Value &v, std::string &out) {
  if (v.isNull()) {
    out += "null";
  } else if (const auto *b = v.asBool()) {
    out += (*b ? "true" : "false");
  } else if (const auto *d = v.asDouble()) {
    if (!std::isfinite(*d)) {
      out += "null";
    } else if (std::floor(*d) == *d && std::fabs(*d) < 9e15) {
      char buf[64];
      std::snprintf(buf, sizeof(buf), "%.0f", *d);
      out += buf;
    } else {
      char buf[64];
      std::snprintf(buf, sizeof(buf), "%.10g", *d);
      out += buf;
    }
  } else if (const auto *s = v.asString()) {
    appendEscapedString(*s, out);
  } else if (const auto *arr = v.asArray()) {
    out.push_back('[');
    for (std::size_t i = 0; i < arr->size(); ++i) {
      if (i > 0) out.push_back(',');
      dumpValue((*arr)[i], out);
    }
    out.push_back(']');
  } else if (const auto *obj = v.asObject()) {
    out.push_back('{');
    for (std::size_t i = 0; i < obj->size(); ++i) {
      if (i > 0) out.push_back(',');
      appendEscapedString((*obj)[i].first, out);
      out.push_back(':');
      dumpValue((*obj)[i].second, out);
    }
    out.push_back('}');
  }
}

inline std::string dump(const Value &v) {
  std::string out;
  out.reserve(256);
  dumpValue(v, out);
  return out;
}

inline std::optional<Value> parse(std::string_view text, std::string *errOut = nullptr) {
  Value v;
  std::string err;
  Parser p(text);
  if (!p.parse(v, err)) {
    if (errOut) *errOut = std::move(err);
    return std::nullopt;
  }
  return v;
}

} // namespace quesail::sql::capi::json
