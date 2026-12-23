// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace quesail::json_mini {

struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolVal = false;
    double numVal = 0.0;
    std::string strVal;
    std::vector<Value> arrVal;
    std::vector<std::pair<std::string, Value>> objVal;

    static Value null() { return Value{}; }
    static Value boolean(bool b) { Value v; v.type = Type::Bool; v.boolVal = b; return v; }
    static Value number(double n) { Value v; v.type = Type::Number; v.numVal = n; return v; }
    static Value integer(int64_t n) { return number(static_cast<double>(n)); }
    static Value string(std::string s) { Value v; v.type = Type::String; v.strVal = std::move(s); return v; }
    static Value array() { Value v; v.type = Type::Array; return v; }
    static Value object() { Value v; v.type = Type::Object; return v; }

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    bool has(const std::string &key) const {
        if (type != Type::Object) return false;
        for (const auto &kv : objVal) if (kv.first == key) return true;
        return false;
    }

    const Value *find(const std::string &key) const {
        if (type != Type::Object) return nullptr;
        for (const auto &kv : objVal) if (kv.first == key) return &kv.second;
        return nullptr;
    }

    void set(const std::string &key, Value val) {
        if (type != Type::Object) { type = Type::Object; objVal.clear(); }
        for (auto &kv : objVal) {
            if (kv.first == key) { kv.second = std::move(val); return; }
        }
        objVal.emplace_back(key, std::move(val));
    }

    std::string toString(const std::string &def = {}) const {
        return type == Type::String ? strVal : def;
    }
    bool toBool(bool def = false) const {
        return type == Type::Bool ? boolVal : def;
    }
    double toDouble(double def = 0.0) const {
        return type == Type::Number ? numVal : def;
    }
    int64_t toInt64(int64_t def = 0) const {
        return type == Type::Number ? static_cast<int64_t>(numVal) : def;
    }
    std::string getString(const std::string &key, const std::string &def = {}) const {
        const auto *v = find(key); return v ? v->toString(def) : def;
    }
    bool getBool(const std::string &key, bool def = false) const {
        const auto *v = find(key); return v ? v->toBool(def) : def;
    }
    double getDouble(const std::string &key, double def = 0.0) const {
        const auto *v = find(key); return v ? v->toDouble(def) : def;
    }
    int64_t getInt64(const std::string &key, int64_t def = 0) const {
        const auto *v = find(key); return v ? v->toInt64(def) : def;
    }
    const std::vector<Value> &getArray(const std::string &key) const {
        static const std::vector<Value> empty;
        const auto *v = find(key);
        return (v && v->isArray()) ? v->arrVal : empty;
    }
};

inline void appendJsonEscaped(std::string &out, const std::string &s) {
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
            if (c < 0x20u) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", unsigned(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

inline void stringifyInto(const Value &v, std::string &out) {
    switch (v.type) {
    case Value::Type::Null: out += "null"; break;
    case Value::Type::Bool: out += (v.boolVal ? "true" : "false"); break;
    case Value::Type::Number: {
        if (!std::isfinite(v.numVal)) {
            out += "null";
            break;
        }
        double intPart = 0.0;
        if (std::modf(v.numVal, &intPart) == 0.0 && v.numVal >= -9007199254740992.0 && v.numVal <= 9007199254740992.0) {
            out += std::to_string(static_cast<int64_t>(v.numVal));
        } else {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", v.numVal);
            out += buf;
        }
        break;
    }
    case Value::Type::String: appendJsonEscaped(out, v.strVal); break;
    case Value::Type::Array:
        out.push_back('[');
        for (size_t i = 0; i < v.arrVal.size(); ++i) {
            if (i > 0) out.push_back(',');
            stringifyInto(v.arrVal[i], out);
        }
        out.push_back(']');
        break;
    case Value::Type::Object:
        out.push_back('{');
        for (size_t i = 0; i < v.objVal.size(); ++i) {
            if (i > 0) out.push_back(',');
            appendJsonEscaped(out, v.objVal[i].first);
            out.push_back(':');
            stringifyInto(v.objVal[i].second, out);
        }
        out.push_back('}');
        break;
    }
}

inline std::string stringify(const Value &v) {
    std::string out;
    out.reserve(128);
    stringifyInto(v, out);
    return out;
}

class Parser {
    const std::string &src_;
    size_t pos_ = 0;
    int depth_ = 0;

    void skipWs() {
        while (pos_ < src_.size() &&
               (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n'))
            ++pos_;
    }

    static void appendUtf8(std::string &out, uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parseHex4(uint32_t &out) {
        if (pos_ + 4 > src_.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = src_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') out |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= uint32_t(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool parseString(std::string &out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) return false;
                const char esc = src_[pos_++];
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
                    uint32_t cp = 0;
                    if (!parseHex4(cp)) return false;
                    if (cp >= 0xD800u && cp <= 0xDBFFu && pos_ + 2 <= src_.size() &&
                        src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!parseHex4(low) || low < 0xDC00u || low > 0xDFFFu) return false;
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: return false;
                }
            } else if (static_cast<unsigned char>(c) < 0x20u) {
                return false;
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parseNumber(double &out) {
        const char *start = src_.c_str() + pos_;
        char *end = nullptr;
        out = std::strtod(start, &end);
        if (end == start) return false;
        pos_ = static_cast<size_t>(end - src_.c_str());
        return true;
    }

    bool parseValue(Value &out) {
        skipWs();
        if (pos_ >= src_.size() || depth_ > 64) return false;
        const char c = src_[pos_];
        if (c == 'n') {
            if (src_.compare(pos_, 4, "null") != 0) return false;
            pos_ += 4; out = Value::null(); return true;
        }
        if (c == 't') {
            if (src_.compare(pos_, 4, "true") != 0) return false;
            pos_ += 4; out = Value::boolean(true); return true;
        }
        if (c == 'f') {
            if (src_.compare(pos_, 5, "false") != 0) return false;
            pos_ += 5; out = Value::boolean(false); return true;
        }
        if (c == '"') {
            std::string s;
            if (!parseString(s)) return false;
            out = Value::string(std::move(s)); return true;
        }
        if (c == '[') {
            ++pos_; ++depth_;
            out = Value::array();
            skipWs();
            if (pos_ < src_.size() && src_[pos_] == ']') { ++pos_; --depth_; return true; }
            while (pos_ < src_.size()) {
                Value item;
                if (!parseValue(item)) return false;
                out.arrVal.push_back(std::move(item));
                skipWs();
                if (pos_ >= src_.size()) return false;
                if (src_[pos_] == ']') { ++pos_; --depth_; return true; }
                if (src_[pos_] != ',') return false;
                ++pos_;
            }
            return false;
        }
        if (c == '{') {
            ++pos_; ++depth_;
            out = Value::object();
            skipWs();
            if (pos_ < src_.size() && src_[pos_] == '}') { ++pos_; --depth_; return true; }
            while (pos_ < src_.size()) {
                skipWs();
                std::string k;
                if (!parseString(k)) return false;
                skipWs();
                if (pos_ >= src_.size() || src_[pos_] != ':') return false;
                ++pos_;
                Value val;
                if (!parseValue(val)) return false;
                out.set(k, std::move(val));
                skipWs();
                if (pos_ >= src_.size()) return false;
                if (src_[pos_] == '}') { ++pos_; --depth_; return true; }
                if (src_[pos_] != ',') return false;
                ++pos_;
            }
            return false;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            double num = 0.0;
            if (!parseNumber(num)) return false;
            out = Value::number(num); return true;
        }
        return false;
    }

public:
    explicit Parser(const std::string &src) : src_(src) {}
    bool parse(Value &out) {
        if (!parseValue(out)) return false;
        skipWs();
        return pos_ == src_.size();
    }
};

inline bool parse(const std::string &input, Value &out) {
    Parser p(input);
    return p.parse(out);
}

inline std::string base64Encode(const unsigned char *data, size_t len) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0u;
        const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0u;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTab[(triple >> 18) & 0x3Fu]);
        out.push_back(kTab[(triple >> 12) & 0x3Fu]);
        out.push_back((i + 1 < len) ? kTab[(triple >> 6) & 0x3Fu] : '=');
        out.push_back((i + 2 < len) ? kTab[triple & 0x3Fu] : '=');
    }
    return out;
}

inline std::string base64Decode(const std::string &b64) {
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    out.reserve((b64.size() / 4) * 3);
    int buf = 0, bits = -8;
    for (unsigned char c : b64) {
        if (c == '=') break;
        const int v = val(c);
        if (v < 0) continue;
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<char>((buf >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

} // namespace quesail::json_mini
