#pragma once

#include "quesail/pro_abi/quesail_pro_abi.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

struct QuesailProSession {
    uint64_t magic = 0;
    int64_t pid = 0;
    std::string appVersion;
    std::string testPublicKeyHex;
};

namespace quesail::pro_internal {

char *allocCString(const std::string &value);
void freeCString(char *ptr);
void setOutString(char **outPtr, const std::string &value);

std::string sha256Hex(std::string_view input);
std::string hmacSha256Hex(std::string_view key, std::string_view message);
std::string base64UrlEncode(const std::vector<uint8_t> &bytes);
bool base64UrlDecode(std::string_view encoded, std::vector<uint8_t> &out);
std::vector<uint8_t> hexToBytes(std::string_view hex);
std::string bytesToHex(const uint8_t *data, size_t len);

// Minimal flat/nested JSON parser sufficient for C ABI request/license payloads.
struct JsonValue {
    enum class Type { Null, Bool, Int, String, Array, Object };
    Type type = Type::Null;
    bool boolVal = false;
    int64_t intVal = 0;
    std::string strVal;
    std::vector<JsonValue> arrVal;
    std::map<std::string, JsonValue> objVal;

    const JsonValue *field(std::string_view key) const;
    std::string asString(const std::string &fallback = {}) const;
    int64_t asInt(int64_t fallback = 0) const;
    bool asBool(bool fallback = false) const;
};

bool parseJson(std::string_view text, JsonValue &out);
std::string jsonEscape(std::string_view input);
std::string dumpJson(const JsonValue &v);

QuesailProStatus verifyHostAndCreateSession(uint32_t requestedAbi,
                                            const char *hostContextJson,
                                            QuesailProSession **outSession);

QuesailProStatus validateSession(QuesailProSession *session);
std::string expectedHostHandshakeTag(int64_t pid, std::string_view version);

} // namespace quesail::pro_internal
