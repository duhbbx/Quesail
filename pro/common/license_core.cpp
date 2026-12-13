#include "license_core.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#if defined(_WIN32)
#  include <windows.h>
#elif defined(__APPLE__)
#  include <CoreFoundation/CoreFoundation.h>
#  include <IOKit/IOKitLib.h>
#  include <sys/stat.h>
#  include <unistd.h>
#else
#  include <sys/stat.h>
#  include <unistd.h>
#endif

#ifdef QUESAIL_HAS_OPENSSL
#  include <openssl/evp.h>
#endif

namespace quesail::pro_internal {
namespace {

// Production Ed25519 verifying public key (32 bytes / 64 hex chars).
// Override at configure time with -DQUESAIL_PRO_LICENSE_PUBKEY_HEX=<64-hex-chars>.
#ifdef QUESAIL_PRO_LICENSE_PUBKEY_HEX
constexpr char kProductionEd25519PubKeyHex[] = QUESAIL_PRO_LICENSE_PUBKEY_HEX;
#else
constexpr char kProductionEd25519PubKeyHex[] =
    "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
#endif

constexpr char kMachineFpSalt[] = "QuesailMachineFP::V1::8c4e9b21a7";
constexpr char kClockHmacKeySalt[] = "QuesailClockHMAC::V1::f2d03a6b11";
constexpr int64_t kMaxClockSkewSeconds = 86400; // 24h tolerance

std::string trimAscii(std::string_view sv) {
    size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start])))
        ++start;
    size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1])))
        --end;
    return std::string(sv.substr(start, end - start));
}

bool readTextFile(const std::filesystem::path &path, std::string &out) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool writeTextFileAtomic(const std::filesystem::path &path, std::string_view content) {
    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out)
            return false;
    }
#if !defined(_WIN32)
    ::chmod(tmp.c_str(), 0600);
#endif
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
    }
    return !ec;
}

std::string readRawHardwareUuid() {
#if defined(__APPLE__)
    CFMutableDictionaryRef matching = IOServiceMatching("IOPlatformExpertDevice");
    if (matching) {
#  if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 120000
        io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, matching);
#  else
        io_service_t service = IOServiceGetMatchingService(kIOMasterPortDefault, matching);
#  endif
        if (service) {
            CFTypeRef prop = IORegistryEntryCreateCFProperty(
                service, CFSTR(kIOPlatformUUIDKey), kCFAllocatorDefault, 0);
            IOObjectRelease(service);
            if (prop) {
                std::string uuid;
                if (CFGetTypeID(prop) == CFStringGetTypeID()) {
                    char buf[256] = {};
                    if (CFStringGetCString(static_cast<CFStringRef>(prop), buf, sizeof(buf), kCFStringEncodingUTF8))
                        uuid = trimAscii(buf);
                }
                CFRelease(prop);
                if (!uuid.empty())
                    return uuid;
            }
        }
    }
#elif defined(_WIN32)
    wchar_t buf[256] = {};
    DWORD bytes = sizeof(buf);
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid",
                       RRF_RT_REG_SZ, nullptr, buf, &bytes) == ERROR_SUCCESS) {
        const int needed = ::WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
        if (needed > 1) {
            std::string utf8(static_cast<size_t>(needed - 1), '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, buf, -1, utf8.data(), needed, nullptr, nullptr);
            return trimAscii(utf8);
        }
    }
#else
    std::string id;
    if (readTextFile("/etc/machine-id", id) && !trimAscii(id).empty())
        return trimAscii(id);
    if (readTextFile("/var/lib/dbus/machine-id", id) && !trimAscii(id).empty())
        return trimAscii(id);
#endif
    char host[256] = {};
#if !defined(_WIN32)
    if (::gethostname(host, sizeof(host)) == 0)
        return std::string("host:") + host;
#endif
    return "unknown-machine";
}

struct ClockState {
    int64_t highWaterUtc = 0;
    std::vector<std::string> revokedIds;
    bool loaded = false;
    bool tampered = false;
};

std::string clockHmacSecret(std::string_view fp) {
    return sha256Hex(std::string(kClockHmacKeySalt) + "|" + std::string(fp));
}

std::string computeClockMac(const ClockState &st, std::string_view fp) {
    std::string canonical = "v=1|hw=" + std::to_string(st.highWaterUtc) + "|rev=";
    for (size_t i = 0; i < st.revokedIds.size(); ++i) {
        if (i > 0)
            canonical.push_back(',');
        canonical += st.revokedIds[i];
    }
    return hmacSha256Hex(clockHmacSecret(fp), canonical);
}

ClockState loadClockState(const std::filesystem::path &storagePath, std::string_view fp) {
    ClockState st;
    if (storagePath.empty())
        return st;
    std::string content;
    if (!readTextFile(storagePath / ".quesail_pro_clock.dat", content))
        return st;

    JsonValue root;
    if (!parseJson(content, root) || root.type != JsonValue::Type::Object) {
        st.tampered = true;
        return st;
    }
    const auto *hwF = root.field("high_water_utc");
    const auto *macF = root.field("mac");
    if (!hwF || !macF) {
        st.tampered = true;
        return st;
    }
    st.highWaterUtc = hwF->asInt(0);
    if (const auto *revF = root.field("revoked_ids"); revF && revF->type == JsonValue::Type::Array) {
        for (const auto &el : revF->arrVal) {
            const std::string id = el.asString();
            if (!id.empty())
                st.revokedIds.push_back(id);
        }
    }
    const std::string expected = computeClockMac(st, fp);
    if (macF->asString() != expected) {
        st.tampered = true;
        return st;
    }
    st.loaded = true;
    return st;
}

void saveClockState(const std::filesystem::path &storagePath, const ClockState &st, std::string_view fp) {
    if (storagePath.empty())
        return;
    JsonValue revArr;
    revArr.type = JsonValue::Type::Array;
    for (const auto &id : st.revokedIds) {
        JsonValue item;
        item.type = JsonValue::Type::String;
        item.strVal = id;
        revArr.arrVal.push_back(std::move(item));
    }
    JsonValue obj;
    obj.type = JsonValue::Type::Object;
    JsonValue vInt;
    vInt.type = JsonValue::Type::Int;
    vInt.intVal = 1;
    JsonValue hwInt;
    hwInt.type = JsonValue::Type::Int;
    hwInt.intVal = st.highWaterUtc;
    JsonValue macStr;
    macStr.type = JsonValue::Type::String;
    macStr.strVal = computeClockMac(st, fp);
    obj.objVal["v"] = std::move(vInt);
    obj.objVal["high_water_utc"] = std::move(hwInt);
    obj.objVal["revoked_ids"] = std::move(revArr);
    obj.objVal["mac"] = std::move(macStr);
    writeTextFileAtomic(storagePath / ".quesail_pro_clock.dat", dumpJson(obj));
}

bool verifyEd25519Signature(const std::vector<uint8_t> &pubKeyRaw,
                            std::string_view message,
                            const std::vector<uint8_t> &signatureRaw) {
#ifdef QUESAIL_HAS_OPENSSL
    if (pubKeyRaw.size() != 32 || signatureRaw.size() != 64)
        return false;
    EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pubKeyRaw.data(), pubKeyRaw.size());
    if (!pkey)
        return false;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    bool ok = false;
    if (ctx && EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, pkey) == 1) {
        ok = (EVP_DigestVerify(ctx,
                               signatureRaw.data(), signatureRaw.size(),
                               reinterpret_cast<const unsigned char *>(message.data()), message.size()) == 1);
    }
    if (ctx)
        EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return ok;
#else
    (void)pubKeyRaw;
    (void)message;
    (void)signatureRaw;
    return false;
#endif
}

std::string resolvePublicKeyHex(QuesailProSession *session) {
#ifdef QUESAIL_PRO_ALLOW_TEST_KEY
    if (session && !session->testPublicKeyHex.empty())
        return session->testPublicKeyHex;
#else
    (void)session;
#endif
    return std::string(kProductionEd25519PubKeyHex);
}

std::string stripUtf8Bom(std::string_view sv) {
    if (sv.size() >= 3 &&
        static_cast<unsigned char>(sv[0]) == 0xEF &&
        static_cast<unsigned char>(sv[1]) == 0xBB &&
        static_cast<unsigned char>(sv[2]) == 0xBF) {
        sv.remove_prefix(3);
    }
    return std::string(sv);
}

bool isTokenChar(unsigned char ch) {
    return std::isalnum(ch) != 0 || ch == '-' || ch == '_' || ch == '.';
}

bool resolveLicenseInputRaw(std::string_view tokenOrFilePath,
                            std::string &rawOut,
                            std::string &errOut) {
    rawOut.clear();
    errOut.clear();
    std::string input = trimAscii(stripUtf8Bom(tokenOrFilePath));
    if (input.size() >= 2 &&
        ((input.front() == '"' && input.back() == '"') ||
         (input.front() == '\'' && input.back() == '\''))) {
        input = trimAscii(std::string_view(input.data() + 1, input.size() - 2));
    }
    if (input.empty()) {
        errOut = "请提供有效的激活凭据文本或 .qlic 激活文件。";
        return false;
    }

    const bool looksInline =
        input.find("QSL1.") != std::string::npos ||
        input.front() == '{' ||
        input.find('\n') != std::string::npos ||
        input.find('\r') != std::string::npos;
    if (looksInline) {
        rawOut = std::move(input);
        return true;
    }

    const std::filesystem::path p = std::filesystem::u8path(input);
    std::error_code ec;
    if (std::filesystem::is_regular_file(p, ec)) {
        std::string content;
        if (!readTextFile(p, content)) {
            errOut = "无法读取指定的 .qlic 激活文件，请检查文件权限。";
            return false;
        }
        rawOut = trimAscii(stripUtf8Bom(content));
        if (rawOut.empty()) {
            errOut = "所选 .qlic 激活文件内容为空。";
            return false;
        }
        return true;
    }

    // Looks like a missing filesystem path rather than an inline token.
    const bool looksLikePath =
        input.find('/') != std::string::npos ||
        input.find('\\') != std::string::npos ||
        (input.size() >= 5 && input.compare(input.size() - 5, 5, ".qlic") == 0);
    if (looksLikePath) {
        errOut = "未找到指定的 .qlic 激活文件：" + input;
        return false;
    }

    rawOut = std::move(input);
    return true;
}

} // namespace

bool verifyEd25519Raw(const std::vector<uint8_t> &pubKeyRaw,
                      std::string_view message,
                      const std::vector<uint8_t> &signatureRaw) {
    return verifyEd25519Signature(pubKeyRaw, message, signatureRaw);
}

std::string extractLicenseToken(std::string_view rawContent) {
    std::string cleaned = trimAscii(stripUtf8Bom(rawContent));
    if (cleaned.empty())
        return {};

    // Support JSON license envelopes: {"token":"QSL1...."} / {"license":"QSL1...."}
    if (cleaned.front() == '{') {
        JsonValue env;
        if (parseJson(cleaned, env) && env.type == JsonValue::Type::Object) {
            for (const char *key : {"token", "license", "qlic_token"}) {
                if (const auto *f = env.field(key)) {
                    const std::string inner = trimAscii(f->asString());
                    if (!inner.empty())
                        return extractLicenseToken(inner);
                }
            }
        }
    }

    // Strip '#' comment lines so header comments never interfere with token extraction,
    // and collapse wrapped whitespace/newlines (resilient to email/IM line breaks).
    std::string stripped;
    stripped.reserve(cleaned.size());
    std::istringstream lines(cleaned);
    std::string line;
    while (std::getline(lines, line)) {
        const std::string t = trimAscii(line);
        if (t.empty() || t.front() == '#')
            continue;
        for (unsigned char c : t) {
            if (!std::isspace(c))
                stripped.push_back(static_cast<char>(c));
        }
    }

    const size_t pos = stripped.find("QSL1.");
    if (pos == std::string::npos)
        return trimAscii(stripped);
    size_t end = pos + 5;
    while (end < stripped.size() && isTokenChar(static_cast<unsigned char>(stripped[end])))
        ++end;
    return stripped.substr(pos, end - pos);
}

bool LicenseEvaluation::hasFeature(std::string_view feat) const {
    if (!active)
        return false;
    for (const auto &f : features) {
        if (f == feat)
            return true;
    }
    return false;
}

std::string platformTag() {
#if defined(__APPLE__)
#  if defined(__aarch64__) || defined(__arm64__)
    return "macos-arm64";
#  else
    return "macos-x86_64";
#  endif
#elif defined(_WIN32)
    return "windows-x64";
#else
#  if defined(__aarch64__)
    return "linux-arm64";
#  else
    return "linux-x64";
#  endif
#endif
}

std::string machineFingerprintHex() {
    static const std::string cached = sha256Hex(std::string(kMachineFpSalt) + "|" + readRawHardwareUuid());
    return cached;
}

std::string buildMachineRequestCode() {
    JsonValue obj;
    obj.type = JsonValue::Type::Object;
    auto mkInt = [](int64_t x) {
        JsonValue v;
        v.type = JsonValue::Type::Int;
        v.intVal = x;
        return v;
    };
    auto mkStr = [](std::string s) {
        JsonValue v;
        v.type = JsonValue::Type::String;
        v.strVal = std::move(s);
        return v;
    };
    obj.objVal["v"] = mkInt(1);
    obj.objVal["platform"] = mkStr(platformTag());
    obj.objVal["machine_fp"] = mkStr(machineFingerprintHex());
    const std::string json = dumpJson(obj);
    std::vector<uint8_t> bytes(json.begin(), json.end());
    return "QREQ-1-" + base64UrlEncode(bytes);
}

LicenseEvaluation evaluateTokenString(QuesailProSession *session,
                                        std::string_view storageDir,
                                        std::string_view tokenText,
                                        bool updateClockFile) {
    LicenseEvaluation eval;
    eval.machineFp = machineFingerprintHex();

    const std::string rawTrimmed = trimAscii(stripUtf8Bom(tokenText));
    if (rawTrimmed.empty())
        return eval;

    const std::string trimmed = extractLicenseToken(rawTrimmed);
    if (trimmed.empty() || trimmed.rfind("QSL1.", 0) != 0) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_INVALID_SIGNATURE;
        eval.errorMessage = "激活凭据格式无效（需为 QSL1.<payload>.<signature> 或有效 .qlic 文件）。";
        return eval;
    }
    const size_t dot1 = 4;
    const size_t dot2 = trimmed.find('.', dot1 + 1);
    if (dot2 == std::string::npos || trimmed.find('.', dot2 + 1) != std::string::npos) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_INVALID_SIGNATURE;
        eval.errorMessage = "激活凭据分段结构损坏。";
        return eval;
    }

    const std::string payloadB64 = trimmed.substr(dot1 + 1, dot2 - (dot1 + 1));
    const std::string sigB64 = trimmed.substr(dot2 + 1);

    std::vector<uint8_t> payloadBytes;
    std::vector<uint8_t> sigBytes;
    if (!base64UrlDecode(payloadB64, payloadBytes) || !base64UrlDecode(sigB64, sigBytes)) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_INVALID_SIGNATURE;
        eval.errorMessage = "激活凭据 Base64URL 解码失败。";
        return eval;
    }

    const std::string pubHex = resolvePublicKeyHex(session);
    const std::vector<uint8_t> pubKeyBytes = hexToBytes(pubHex);
    const std::string signedMsg = "QSL1." + payloadB64;
    if (!verifyEd25519Signature(pubKeyBytes, signedMsg, sigBytes)) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_INVALID_SIGNATURE;
        eval.errorMessage = "激活凭据 Ed25519 数字签名校验失败（凭据可能被篡改或公钥不匹配）。";
        return eval;
    }

    const std::string payloadJson(payloadBytes.begin(), payloadBytes.end());
    JsonValue payload;
    if (!parseJson(payloadJson, payload) || payload.type != JsonValue::Type::Object) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_INVALID_SIGNATURE;
        eval.errorMessage = "激活凭据载荷 JSON 解析失败。";
        return eval;
    }

    eval.licenseId = payload.field("lic_id") ? payload.field("lic_id")->asString() : "";
    eval.plan = payload.field("plan") ? payload.field("plan")->asString("pro") : "pro";
    eval.customer = payload.field("customer") ? payload.field("customer")->asString() : "";
    eval.mode = payload.field("mode") ? payload.field("mode")->asString("offline") : "offline";
    eval.issuedAt = payload.field("issued_at") ? payload.field("issued_at")->asInt(0) : 0;
    eval.notBefore = payload.field("not_before") ? payload.field("not_before")->asInt(eval.issuedAt) : eval.issuedAt;
    eval.expiresAt = payload.field("expires_at") ? payload.field("expires_at")->asInt(0) : 0;

    if (const auto *feats = payload.field("features"); feats && feats->type == JsonValue::Type::Array) {
        for (const auto &f : feats->arrVal) {
            const std::string name = f.asString();
            if (!name.empty())
                eval.features.push_back(name);
        }
    }

    if (const auto *lim = payload.field("limits"); lim && lim->type == JsonValue::Type::Object) {
        if (const auto *v = lim->field("max_seats")) eval.limits.maxSeats = v->asInt(1);
        if (const auto *v = lim->field("pdf_max_pages")) eval.limits.pdfMaxPages = v->asInt(100);
        if (const auto *v = lim->field("assessment_max_pages")) eval.limits.assessmentMaxPages = v->asInt(50);
        if (const auto *v = lim->field("migration_max_tables")) eval.limits.migrationMaxTables = v->asInt(100);
        if (const auto *v = lim->field("migration_max_bytes")) {
            eval.limits.migrationMaxBytes = v->asInt(500LL * 1024LL * 1024LL);
        } else if (const auto *mb = lim->field("migration_max_mb")) {
            const int64_t mbVal = mb->asInt(500);
            eval.limits.migrationMaxBytes = (mbVal < 0) ? -1 : (mbVal * 1024LL * 1024LL);
        }
    }

    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    if (eval.expiresAt > now)
        eval.remainingDays = (eval.expiresAt - now + 86399) / 86400;

    if (eval.limits.maxSeats < 1) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_SEAT_LIMIT;
        eval.errorMessage = "激活凭据席位数量无效（必须 >= 1）。";
        return eval;
    }

    const std::string boundFp = payload.field("machine_fp") ? payload.field("machine_fp")->asString() : "";
    if (eval.mode == "offline" && boundFp.empty()) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_MACHINE_MISMATCH;
        eval.errorMessage = "离线激活凭据缺少绑定机器指纹。";
        return eval;
    }
    if (!boundFp.empty() && boundFp != eval.machineFp) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_MACHINE_MISMATCH;
        eval.errorMessage = "此激活凭据绑定于其他设备，与当前机器指纹不匹配。";
        return eval;
    }

    const std::filesystem::path storagePath{std::string(storageDir)};
    ClockState clockState = loadClockState(storagePath, eval.machineFp);
    if (!eval.licenseId.empty() &&
        std::find(clockState.revokedIds.begin(), clockState.revokedIds.end(), eval.licenseId) !=
            clockState.revokedIds.end()) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_INVALID_SIGNATURE;
        eval.errorMessage = "该激活凭据已在本机生成离线解绑回执并注销，无法重复使用。";
        return eval;
    }

    if (clockState.loaded && now + kMaxClockSkewSeconds < clockState.highWaterUtc) {
        eval.clockRollbackDetected = true;
        eval.errorStatus = QS_PRO_ERR_LICENSE_EXPIRED;
        eval.errorMessage = "检测到系统时钟被大幅回调，请校准系统时间后重新验证商业版授权。";
        return eval;
    }
    if (eval.issuedAt > 0 && now + kMaxClockSkewSeconds < eval.issuedAt) {
        eval.clockRollbackDetected = true;
        eval.errorStatus = QS_PRO_ERR_LICENSE_EXPIRED;
        eval.errorMessage = "当前系统时间早于凭据签发时间，请检查系统时钟设置。";
        return eval;
    }
    if (now < eval.notBefore) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_EXPIRED;
        eval.errorMessage = "激活凭据尚未到达生效时间。";
        return eval;
    }
    if (eval.expiresAt <= 0 || now > eval.expiresAt) {
        eval.errorStatus = QS_PRO_ERR_LICENSE_EXPIRED;
        eval.errorMessage = "商业版激活凭据已过期，请续费或重新签发。";
        return eval;
    }

    if (updateClockFile && !storagePath.empty()) {
        if (now > clockState.highWaterUtc) {
            clockState.highWaterUtc = now;
            saveClockState(storagePath, clockState, eval.machineFp);
        }
    }

    eval.remainingDays = std::max<int64_t>(0, (eval.expiresAt - now + 86399) / 86400);
    eval.active = true;
    eval.errorStatus = QS_PRO_OK;
    eval.errorMessage.clear();
    return eval;
}

LicenseEvaluation evaluateStoredLicense(QuesailProSession *session, std::string_view storageDir) {
    LicenseEvaluation eval;
    eval.machineFp = machineFingerprintHex();
    if (storageDir.empty())
        return eval;
    const std::filesystem::path licPath = std::filesystem::path(std::string(storageDir)) / "license.qlic";
    std::string token;
    if (!readTextFile(licPath, token) || trimAscii(token).empty())
        return eval;
    return evaluateTokenString(session, storageDir, token, true);
}

LicenseEvaluation inspectLicenseInput(QuesailProSession *session,
                                        std::string_view storageDir,
                                        std::string_view tokenOrFilePath,
                                        std::string &errorOut) {
    errorOut.clear();
    std::string raw;
    if (!resolveLicenseInputRaw(tokenOrFilePath, raw, errorOut)) {
        LicenseEvaluation errEval;
        errEval.machineFp = machineFingerprintHex();
        errEval.errorStatus = QS_PRO_ERR_INVALID_ARG;
        errEval.errorMessage = errorOut;
        return errEval;
    }
    LicenseEvaluation eval = evaluateTokenString(session, storageDir, raw, false);
    if (!eval.active)
        errorOut = eval.errorMessage;
    return eval;
}

LicenseEvaluation activateLicenseInput(QuesailProSession *session,
                                       std::string_view storageDir,
                                       std::string_view tokenOrFilePath,
                                       std::string &errorOut) {
    errorOut.clear();
    std::string raw;
    if (!resolveLicenseInputRaw(tokenOrFilePath, raw, errorOut)) {
        LicenseEvaluation errEval;
        errEval.machineFp = machineFingerprintHex();
        errEval.errorStatus = QS_PRO_ERR_INVALID_ARG;
        errEval.errorMessage = errorOut;
        return errEval;
    }

    const std::string canonicalToken = extractLicenseToken(raw);
    LicenseEvaluation eval = evaluateTokenString(session, storageDir, canonicalToken, true);
    if (!eval.active) {
        errorOut = eval.errorMessage;
        return eval;
    }

    if (!storageDir.empty()) {
        const std::filesystem::path licPath = std::filesystem::path(std::string(storageDir)) / "license.qlic";
        if (!writeTextFileAtomic(licPath, canonicalToken + "\n")) {
            eval.active = false;
            eval.errorStatus = QS_PRO_ERR_INTERNAL;
            eval.errorMessage = "无法将激活凭据写入本地授权目录。";
            errorOut = eval.errorMessage;
            return eval;
        }
    }
    return eval;
}

bool deactivateStoredLicense(QuesailProSession *session,
                             std::string_view storageDir,
                             std::string &receiptOut,
                             std::string &errorOut) {
    receiptOut.clear();
    errorOut.clear();
    if (storageDir.empty()) {
        errorOut = "授权存储目录为空。";
        return false;
    }
    const std::filesystem::path base{std::string(storageDir)};
    const std::filesystem::path licPath = base / "license.qlic";
    std::string token;
    if (!readTextFile(licPath, token) || trimAscii(token).empty()) {
        errorOut = "当前设备尚未激活商业版凭据。";
        return false;
    }
    const LicenseEvaluation eval = evaluateTokenString(session, storageDir, token, false);
    const std::string fp = machineFingerprintHex();
    ClockState clockState = loadClockState(base, fp);
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    clockState.highWaterUtc = std::max(clockState.highWaterUtc, now);
    if (!eval.licenseId.empty() &&
        std::find(clockState.revokedIds.begin(), clockState.revokedIds.end(), eval.licenseId) ==
            clockState.revokedIds.end()) {
        clockState.revokedIds.push_back(eval.licenseId);
    }
    saveClockState(base, clockState, fp);

    std::error_code ec;
    std::filesystem::remove(licPath, ec);

    JsonValue rec;
    rec.type = JsonValue::Type::Object;
    auto mkStr = [](std::string s) {
        JsonValue v;
        v.type = JsonValue::Type::String;
        v.strVal = std::move(s);
        return v;
    };
    auto mkInt = [](int64_t x) {
        JsonValue v;
        v.type = JsonValue::Type::Int;
        v.intVal = x;
        return v;
    };
    rec.objVal["v"] = mkInt(1);
    rec.objVal["lic_id"] = mkStr(eval.licenseId);
    rec.objVal["machine_fp"] = mkStr(fp);
    rec.objVal["deactivated_at"] = mkInt(now);
    const std::string payloadJson = dumpJson(rec);
    const std::vector<uint8_t> bytes(payloadJson.begin(), payloadJson.end());
    const std::string bodyB64 = base64UrlEncode(bytes);
    const std::string tag = hmacSha256Hex(clockHmacSecret(fp), "QDEACT-1-" + bodyB64).substr(0, 16);
    receiptOut = "QDEACT-1-" + bodyB64 + "." + tag;
    return true;
}

std::string licenseEvaluationToJson(const LicenseEvaluation &eval) {
    auto mkStr = [](std::string s) {
        JsonValue v;
        v.type = JsonValue::Type::String;
        v.strVal = std::move(s);
        return v;
    };
    auto mkInt = [](int64_t x) {
        JsonValue v;
        v.type = JsonValue::Type::Int;
        v.intVal = x;
        return v;
    };
    auto mkBool = [](bool b) {
        JsonValue v;
        v.type = JsonValue::Type::Bool;
        v.boolVal = b;
        return v;
    };

    JsonValue featArr;
    featArr.type = JsonValue::Type::Array;
    for (const auto &f : eval.features)
        featArr.arrVal.push_back(mkStr(f));

    JsonValue limObj;
    limObj.type = JsonValue::Type::Object;
    limObj.objVal["max_seats"] = mkInt(eval.limits.maxSeats);
    limObj.objVal["pdf_max_pages"] = mkInt(eval.active && eval.hasFeature("doc_export_unlimited") ? eval.limits.pdfMaxPages : 100);
    limObj.objVal["assessment_max_pages"] = mkInt(eval.active && eval.hasFeature("doc_export_unlimited") ? eval.limits.assessmentMaxPages : 50);
    limObj.objVal["migration_max_tables"] = mkInt(eval.active && eval.hasFeature("migration_unlimited") ? eval.limits.migrationMaxTables : 100);
    limObj.objVal["migration_max_bytes"] = mkInt(eval.active && eval.hasFeature("migration_unlimited") ? eval.limits.migrationMaxBytes : 500LL * 1024LL * 1024LL);

    JsonValue obj;
    obj.type = JsonValue::Type::Object;
    obj.objVal["active"] = mkBool(eval.active);
    obj.objVal["error_status"] = mkInt(static_cast<int64_t>(eval.errorStatus));
    obj.objVal["error_message"] = mkStr(eval.errorMessage);
    obj.objVal["license_id"] = mkStr(eval.licenseId);
    obj.objVal["plan"] = mkStr(!eval.licenseId.empty() ? eval.plan : "community");
    obj.objVal["customer"] = mkStr(eval.customer);
    obj.objVal["mode"] = mkStr(!eval.licenseId.empty() ? eval.mode : "community");
    obj.objVal["features"] = std::move(featArr);
    obj.objVal["limits"] = std::move(limObj);
    obj.objVal["issued_at"] = mkInt(eval.issuedAt);
    obj.objVal["not_before"] = mkInt(eval.notBefore);
    obj.objVal["expires_at"] = mkInt(eval.expiresAt);
    obj.objVal["remaining_days"] = mkInt(eval.remainingDays);
    obj.objVal["clock_rollback_detected"] = mkBool(eval.clockRollbackDetected);
    obj.objVal["machine_fp"] = mkStr(eval.machineFp);
    obj.objVal["doc_export_unlimited"] = mkBool(eval.hasFeature("doc_export_unlimited"));
    obj.objVal["migration_unlimited"] = mkBool(eval.hasFeature("migration_unlimited"));
    obj.objVal["collab_enabled"] = mkBool(eval.hasFeature("collab"));
    return dumpJson(obj);
}

} // namespace quesail::pro_internal
