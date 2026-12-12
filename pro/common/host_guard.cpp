#include "host_guard.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>

#if defined(_WIN32)
#  include <process.h>
#  include <windows.h>
#else
#  include <unistd.h>
#endif

#if defined(__APPLE__) && defined(QUESAIL_PRO_STRICT_HOST_SIGNATURE)
#  include <CoreFoundation/CoreFoundation.h>
#  include <Security/Security.h>
#endif

#ifdef QUESAIL_HAS_OPENSSL
#  include <openssl/evp.h>
#  include <openssl/hmac.h>
#  include <openssl/sha.h>
#endif

namespace quesail::pro_internal {
namespace {

constexpr uint64_t kSessionMagic = 0x515350524f303156ULL; // "QSPRO01V"
constexpr char kHostSalt[] = "QuesailProHostHandshake::V1::app.quesail.database";

std::mutex &sessionRegistryMutex() {
    static std::mutex m;
    return m;
}

std::unordered_set<QuesailProSession *> &sessionRegistry() {
    static std::unordered_set<QuesailProSession *> s;
    return s;
}

int64_t currentProcessId() {
#if defined(_WIN32)
    return static_cast<int64_t>(::GetCurrentProcessId());
#else
    return static_cast<int64_t>(::getpid());
#endif
}

bool constantTimeEquals(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
        return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

bool checkStrictPlatformHost() {
#ifdef QUESAIL_PRO_STRICT_HOST_SIGNATURE
#  if defined(__APPLE__)
    if (std::getenv("DYLD_INSERT_LIBRARIES") != nullptr)
        return false;
    SecCodeRef selfCode = nullptr;
    if (SecCodeCopySelf(kSecCSDefaultFlags, &selfCode) != errSecSuccess || !selfCode)
        return false;
    bool ok = false;
    CFStringRef reqStr = CFSTR("identifier \"app.quesail.database\"");
    SecRequirementRef req = nullptr;
    if (SecRequirementCreateWithString(reqStr, kSecCSDefaultFlags, &req) == errSecSuccess && req) {
        ok = (SecCodeCheckValidity(selfCode, kSecCSDefaultFlags, req) == errSecSuccess);
        CFRelease(req);
    }
    CFRelease(selfCode);
    return ok;
#  elif defined(__linux__)
    if (std::getenv("LD_PRELOAD") != nullptr)
        return false;
    return true;
#  else
    wchar_t pathBuf[MAX_PATH] = {};
    const DWORD len = ::GetModuleFileNameW(nullptr, pathBuf, MAX_PATH);
    return len > 0;
#  endif
#else
    return true;
#endif
}

// Fallback portable SHA-256 when OpenSSL is disabled (e.g. Win7 MinGW)
void sha256RawFallback(const uint8_t *data, size_t len, uint8_t out[32]) {
    static constexpr uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    const uint64_t totalBits = static_cast<uint64_t>(len) * 8ULL;
    std::vector<uint8_t> buf(data, data + len);
    buf.push_back(0x80);
    while ((buf.size() % 64) != 56)
        buf.push_back(0x00);
    for (int i = 7; i >= 0; --i)
        buf.push_back(static_cast<uint8_t>((totalBits >> (i * 8)) & 0xffU));

    auto rotr = [](uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); };
    for (size_t off = 0; off < buf.size(); off += 64) {
        uint32_t w[64] = {};
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(buf[off + i * 4]) << 24) | (uint32_t(buf[off + i * 4 + 1]) << 16) |
                   (uint32_t(buf[off + i * 4 + 2]) << 8) | uint32_t(buf[off + i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }
    for (int i = 0; i < 8; ++i) {
        out[i * 4] = static_cast<uint8_t>((h[i] >> 24) & 0xffu);
        out[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xffu);
        out[i * 4 + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xffu);
        out[i * 4 + 3] = static_cast<uint8_t>(h[i] & 0xffu);
    }
}

class MiniJsonParser {
public:
    explicit MiniJsonParser(std::string_view src) : src_(src) {}

    bool parseRoot(JsonValue &out) {
        skipWs();
        if (!parseValue(out))
            return false;
        skipWs();
        return pos_ == src_.size();
    }

private:
    std::string_view src_;
    size_t pos_ = 0;

    void skipWs() {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_])))
            ++pos_;
    }

    bool parseValue(JsonValue &out) {
        skipWs();
        if (pos_ >= src_.size())
            return false;
        const char ch = src_[pos_];
        if (ch == '{')
            return parseObject(out);
        if (ch == '[')
            return parseArray(out);
        if (ch == '"') {
            out = JsonValue{};
            out.type = JsonValue::Type::String;
            return parseString(out.strVal);
        }
        if (ch == 't' && src_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out = JsonValue{};
            out.type = JsonValue::Type::Bool;
            out.boolVal = true;
            return true;
        }
        if (ch == 'f' && src_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out = JsonValue{};
            out.type = JsonValue::Type::Bool;
            out.boolVal = false;
            return true;
        }
        if (ch == 'n' && src_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out = JsonValue{};
            out.type = JsonValue::Type::Null;
            return true;
        }
        if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) {
            size_t end = pos_;
            if (src_[end] == '-')
                ++end;
            if (end >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[end])))
                return false;
            while (end < src_.size() && std::isdigit(static_cast<unsigned char>(src_[end])))
                ++end;
            if (end < src_.size() && (src_[end] == '.' || src_[end] == 'e' || src_[end] == 'E')) {
                while (end < src_.size() && (std::isdigit(static_cast<unsigned char>(src_[end])) || src_[end] == '.' ||
                                             src_[end] == 'e' || src_[end] == 'E' || src_[end] == '+' || src_[end] == '-'))
                    ++end;
            }
            const std::string numStr(src_.substr(pos_, end - pos_));
            pos_ = end;
            out = JsonValue{};
            out.type = JsonValue::Type::Int;
            out.intVal = std::strtoll(numStr.c_str(), nullptr, 10);
            return true;
        }
        return false;
    }

    bool parseString(std::string &out) {
        if (pos_ >= src_.size() || src_[pos_] != '"')
            return false;
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const char ch = src_[pos_++];
            if (ch == '"')
                return true;
            if (ch == '\\') {
                if (pos_ >= src_.size())
                    return false;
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
                    if (pos_ + 4 > src_.size())
                        return false;
                    unsigned int cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = src_[pos_++];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= unsigned(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= unsigned(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= unsigned(h - 'A' + 10);
                        else return false;
                    }
                    if (cp < 0x80) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800) {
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
                    out.push_back(esc);
                    break;
                }
            } else {
                out.push_back(ch);
            }
        }
        return false;
    }

    bool parseArray(JsonValue &out) {
        if (pos_ >= src_.size() || src_[pos_] != '[')
            return false;
        ++pos_;
        out = JsonValue{};
        out.type = JsonValue::Type::Array;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parseValue(elem))
                return false;
            out.arrVal.push_back(std::move(elem));
            skipWs();
            if (pos_ >= src_.size())
                return false;
            if (src_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (src_[pos_] != ',')
                return false;
            ++pos_;
        }
    }

    bool parseObject(JsonValue &out) {
        if (pos_ >= src_.size() || src_[pos_] != '{')
            return false;
        ++pos_;
        out = JsonValue{};
        out.type = JsonValue::Type::Object;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skipWs();
            std::string key;
            if (!parseString(key))
                return false;
            skipWs();
            if (pos_ >= src_.size() || src_[pos_] != ':')
                return false;
            ++pos_;
            JsonValue val;
            if (!parseValue(val))
                return false;
            out.objVal.emplace(std::move(key), std::move(val));
            skipWs();
            if (pos_ >= src_.size())
                return false;
            if (src_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (src_[pos_] != ',')
                return false;
            ++pos_;
        }
    }
};

} // namespace

char *allocCString(const std::string &value) {
    char *mem = static_cast<char *>(std::malloc(value.size() + 1));
    if (!mem)
        return nullptr;
    if (!value.empty())
        std::memcpy(mem, value.data(), value.size());
    mem[value.size()] = '\0';
    return mem;
}

void freeCString(char *ptr) {
    std::free(ptr);
}

void setOutString(char **outPtr, const std::string &value) {
    if (!outPtr)
        return;
    *outPtr = allocCString(value);
}

std::string bytesToHex(const uint8_t *data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0f]);
        out.push_back(kHex[data[i] & 0x0f]);
    }
    return out;
}

std::vector<uint8_t> hexToBytes(std::string_view hex) {
    auto hexNibble = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    if ((hex.size() % 2) != 0)
        return {};
    std::vector<uint8_t> out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        const int hi = hexNibble(hex[i]);
        const int lo = hexNibble(hex[i + 1]);
        if (hi < 0 || lo < 0)
            return {};
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}

std::string sha256Hex(std::string_view input) {
    uint8_t digest[32] = {};
#ifdef QUESAIL_HAS_OPENSSL
    unsigned int outLen = 0;
    EVP_Digest(input.data(), input.size(), digest, &outLen, EVP_sha256(), nullptr);
#else
    sha256RawFallback(reinterpret_cast<const uint8_t *>(input.data()), input.size(), digest);
#endif
    return bytesToHex(digest, 32);
}

std::string hmacSha256Hex(std::string_view key, std::string_view message) {
    uint8_t digest[32] = {};
#ifdef QUESAIL_HAS_OPENSSL
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
         reinterpret_cast<const unsigned char *>(message.data()), message.size(), digest, &len);
#else
    std::array<uint8_t, 64> blockKey{};
    if (key.size() > 64) {
        sha256RawFallback(reinterpret_cast<const uint8_t *>(key.data()), key.size(), blockKey.data());
    } else if (!key.empty()) {
        std::memcpy(blockKey.data(), key.data(), key.size());
    }
    std::vector<uint8_t> inner(64 + message.size());
    std::vector<uint8_t> outer(64 + 32);
    for (size_t i = 0; i < 64; ++i) {
        inner[i] = static_cast<uint8_t>(blockKey[i] ^ 0x36);
        outer[i] = static_cast<uint8_t>(blockKey[i] ^ 0x5c);
    }
    if (!message.empty())
        std::memcpy(inner.data() + 64, message.data(), message.size());
    sha256RawFallback(inner.data(), inner.size(), outer.data() + 64);
    sha256RawFallback(outer.data(), outer.size(), digest);
#endif
    return bytesToHex(digest, 32);
}

std::string base64UrlEncode(const std::vector<uint8_t> &bytes) {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const uint32_t b0 = bytes[i];
        const bool has1 = (i + 1) < bytes.size();
        const bool has2 = (i + 2) < bytes.size();
        const uint32_t b1 = has1 ? bytes[i + 1] : 0;
        const uint32_t b2 = has2 ? bytes[i + 2] : 0;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kAlphabet[(triple >> 18) & 0x3f]);
        out.push_back(kAlphabet[(triple >> 12) & 0x3f]);
        if (has1)
            out.push_back(kAlphabet[(triple >> 6) & 0x3f]);
        if (has2)
            out.push_back(kAlphabet[triple & 0x3f]);
    }
    return out;
}

bool base64UrlDecode(std::string_view encoded, std::vector<uint8_t> &out) {
    auto val = [](char ch) -> int {
        if (ch >= 'A' && ch <= 'Z') return ch - 'A';
        if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
        if (ch >= '0' && ch <= '9') return ch - '0' + 52;
        if (ch == '-' || ch == '+') return 62;
        if (ch == '_' || ch == '/') return 63;
        return -1;
    };
    while (!encoded.empty() && encoded.back() == '=')
        encoded.remove_suffix(1);
    out.clear();
    if ((encoded.size() % 4) == 1)
        return false;
    out.reserve((encoded.size() * 3) / 4);
    for (size_t i = 0; i < encoded.size(); i += 4) {
        const int v0 = val(encoded[i]);
        const int v1 = val(encoded[i + 1]);
        if (v0 < 0 || v1 < 0)
            return false;
        const bool has2 = (i + 2) < encoded.size();
        const bool has3 = (i + 3) < encoded.size();
        const int v2 = has2 ? val(encoded[i + 2]) : 0;
        const int v3 = has3 ? val(encoded[i + 3]) : 0;
        if ((has2 && v2 < 0) || (has3 && v3 < 0))
            return false;
        const uint32_t quad = (uint32_t(v0) << 18) | (uint32_t(v1) << 12) | (uint32_t(v2) << 6) | uint32_t(v3);
        out.push_back(static_cast<uint8_t>((quad >> 16) & 0xff));
        if (has2)
            out.push_back(static_cast<uint8_t>((quad >> 8) & 0xff));
        if (has3)
            out.push_back(static_cast<uint8_t>(quad & 0xff));
    }
    return true;
}

const JsonValue *JsonValue::field(std::string_view key) const {
    if (type != Type::Object)
        return nullptr;
    const auto it = objVal.find(std::string(key));
    return it != objVal.end() ? &it->second : nullptr;
}

std::string JsonValue::asString(const std::string &fallback) const {
    return type == Type::String ? strVal : fallback;
}

int64_t JsonValue::asInt(int64_t fallback) const {
    return type == Type::Int ? intVal : fallback;
}

bool JsonValue::asBool(bool fallback) const {
    return type == Type::Bool ? boolVal : fallback;
}

bool parseJson(std::string_view text, JsonValue &out) {
    MiniJsonParser parser(text);
    return parser.parseRoot(out);
}

std::string jsonEscape(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char ch : input) {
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
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", ch);
                out += buf;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    return out;
}

std::string dumpJson(const JsonValue &v) {
    switch (v.type) {
    case JsonValue::Type::Null:
        return "null";
    case JsonValue::Type::Bool:
        return v.boolVal ? "true" : "false";
    case JsonValue::Type::Int:
        return std::to_string(v.intVal);
    case JsonValue::Type::String:
        return "\"" + jsonEscape(v.strVal) + "\"";
    case JsonValue::Type::Array: {
        std::string out = "[";
        for (size_t i = 0; i < v.arrVal.size(); ++i) {
            if (i > 0)
                out.push_back(',');
            out += dumpJson(v.arrVal[i]);
        }
        out.push_back(']');
        return out;
    }
    case JsonValue::Type::Object: {
        std::string out = "{";
        bool first = true;
        for (const auto &[k, val] : v.objVal) {
            if (!first)
                out.push_back(',');
            first = false;
            out += "\"" + jsonEscape(k) + "\":" + dumpJson(val);
        }
        out.push_back('}');
        return out;
    }
    }
    return "null";
}

std::string expectedHostHandshakeTag(int64_t pid, std::string_view version) {
    return sha256Hex(std::string(kHostSalt) + "|" + std::to_string(pid) + "|" + std::string(version));
}

QuesailProStatus verifyHostAndCreateSession(uint32_t requestedAbi,
                                            const char *hostContextJson,
                                            QuesailProSession **outSession) {
    if (!outSession)
        return QS_PRO_ERR_INVALID_ARG;
    *outSession = nullptr;
    if (requestedAbi != QUESAIL_PRO_ABI_VERSION || !hostContextJson || !hostContextJson[0])
        return QS_PRO_ERR_HOST_DENIED;
    if (!checkStrictPlatformHost())
        return QS_PRO_ERR_HOST_DENIED;

    JsonValue root;
    if (!parseJson(hostContextJson, root) || root.type != JsonValue::Type::Object)
        return QS_PRO_ERR_HOST_DENIED;

    const auto *appField = root.field("app");
    const auto *pidField = root.field("pid");
    const auto *verField = root.field("version");
    const auto *tagField = root.field("nonce_tag");
    if (!appField || !pidField || !verField || !tagField)
        return QS_PRO_ERR_HOST_DENIED;
    if (appField->asString() != "Quesail")
        return QS_PRO_ERR_HOST_DENIED;

    const int64_t pid = pidField->asInt(-1);
    if (pid != currentProcessId())
        return QS_PRO_ERR_HOST_DENIED;

    const std::string version = verField->asString();
    const std::string tag = tagField->asString();
    if (version.empty() || !constantTimeEquals(tag, expectedHostHandshakeTag(pid, version)))
        return QS_PRO_ERR_HOST_DENIED;

    auto *session = new QuesailProSession;
    session->magic = kSessionMagic;
    session->pid = pid;
    session->appVersion = version;

#ifdef QUESAIL_PRO_ALLOW_TEST_KEY
    if (const auto *tk = root.field("test_pubkey_hex"))
        session->testPublicKeyHex = tk->asString();
#endif

    {
        std::lock_guard<std::mutex> lock(sessionRegistryMutex());
        sessionRegistry().insert(session);
    }
    *outSession = session;
    return QS_PRO_OK;
}

QuesailProStatus validateSession(QuesailProSession *session) {
    if (!session)
        return QS_PRO_ERR_SESSION_INVALID;
    std::lock_guard<std::mutex> lock(sessionRegistryMutex());
    if (sessionRegistry().count(session) == 0 || session->magic != kSessionMagic ||
        session->pid != currentProcessId()) {
        return QS_PRO_ERR_SESSION_INVALID;
    }
    return QS_PRO_OK;
}

} // namespace quesail::pro_internal
