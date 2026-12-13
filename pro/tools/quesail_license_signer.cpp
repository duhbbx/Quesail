#include "common/host_guard.hpp"
#include "common/license_core.hpp"

#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifdef QUESAIL_HAS_OPENSSL
#  include <openssl/evp.h>
#endif

namespace {

using namespace quesail::pro_internal;

bool writeFile(const std::string &path, const std::string &content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    return static_cast<bool>(out);
}

bool readFile(const std::string &path, std::string &content) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    content = ss.str();
    return true;
}

std::string trimStr(std::string_view sv) {
    if (sv.size() >= 3 &&
        static_cast<unsigned char>(sv[0]) == 0xEF &&
        static_cast<unsigned char>(sv[1]) == 0xBB &&
        static_cast<unsigned char>(sv[2]) == 0xBF) {
        sv.remove_prefix(3);
    }
    size_t b = 0;
    while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b])))
        ++b;
    size_t e = sv.size();
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1])))
        --e;
    return std::string(sv.substr(b, e - b));
}

std::string formatUtcTimestamp(int64_t ts) {
    if (ts <= 0)
        return "n/a";
    std::time_t tt = static_cast<std::time_t>(ts);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &tt);
#else
    gmtime_r(&tt, &utc);
#endif
    char buf[32] = {};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(buf);
}

std::string extractPrefixedToken(std::string_view raw, std::string_view prefix) {
    const std::string cleaned = trimStr(raw);
    if (cleaned.empty())
        return {};
    std::string collapsed;
    collapsed.reserve(cleaned.size());
    std::istringstream iss(cleaned);
    std::string line;
    while (std::getline(iss, line)) {
        const std::string t = trimStr(line);
        if (t.empty() || t.front() == '#')
            continue;
        for (unsigned char ch : t) {
            if (!std::isspace(ch))
                collapsed.push_back(static_cast<char>(ch));
        }
    }
    const size_t pos = collapsed.find(prefix);
    if (pos == std::string::npos)
        return {};
    size_t end = pos + prefix.size();
    while (end < collapsed.size()) {
        const unsigned char ch = static_cast<unsigned char>(collapsed[end]);
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.')
            ++end;
        else
            break;
    }
    return collapsed.substr(pos, end - pos);
}

struct ParsedRequestInfo {
    bool ok = false;
    std::string requestCode;
    std::string machineFp;
    std::string platform;
    std::string hostname;
    std::string appVersion;
    std::string createdAt;
    std::string error;
};

ParsedRequestInfo parseRequestInput(std::string_view rawOrPath, bool allowFilePath) {
    ParsedRequestInfo info;
    std::string content = trimStr(rawOrPath);
    if (allowFilePath && content.find("QREQ-1-") == std::string::npos && content.front() != '{') {
        std::string fileText;
        if (!readFile(content, fileText)) {
            info.error = "Unable to read request file: " + content;
            return info;
        }
        content = trimStr(fileText);
    }

    std::string reqCode;
    if (!content.empty() && content.front() == '{') {
        JsonValue env;
        if (parseJson(content, env) && env.type == JsonValue::Type::Object) {
            if (const auto *v = env.field("request_code")) reqCode = trimStr(v->asString());
            if (const auto *v = env.field("hostname")) info.hostname = v->asString();
            if (const auto *v = env.field("platform")) info.platform = v->asString();
            if (const auto *v = env.field("app_version")) info.appVersion = v->asString();
            if (const auto *v = env.field("created_at")) info.createdAt = v->asString();
            if (reqCode.empty()) {
                if (const auto *fp = env.field("machine_fingerprint")) info.machineFp = fp->asString();
                if (info.machineFp.empty()) {
                    if (const auto *fp2 = env.field("machine_fp")) info.machineFp = fp2->asString();
                }
            }
        }
    }
    if (reqCode.empty())
        reqCode = extractPrefixedToken(content, "QREQ-1-");

    if (!reqCode.empty()) {
        if (reqCode.rfind("QREQ-1-", 0) != 0) {
            info.error = "Invalid QREQ-1-... machine request code.";
            return info;
        }
        std::vector<uint8_t> reqRaw;
        if (!base64UrlDecode(reqCode.substr(7), reqRaw)) {
            info.error = "Failed to decode machine request code.";
            return info;
        }
        JsonValue reqJson;
        if (!parseJson(std::string(reqRaw.begin(), reqRaw.end()), reqJson) || !reqJson.field("machine_fp")) {
            info.error = "Malformed machine request payload.";
            return info;
        }
        info.requestCode = reqCode;
        info.machineFp = reqJson.field("machine_fp")->asString();
        if (info.platform.empty() && reqJson.field("platform"))
            info.platform = reqJson.field("platform")->asString();
        info.ok = !info.machineFp.empty();
        if (!info.ok)
            info.error = "Machine fingerprint is empty in request payload.";
        return info;
    }

    if (!info.machineFp.empty()) {
        info.ok = true;
        return info;
    }

    info.error = "No valid QREQ-1-... request code found.";
    return info;
}

bool verifyLicenseTokenWithPubHex(const std::string &token,
                                 const std::string &pubHex,
                                 JsonValue &payloadOut,
                                 bool &sigCheckedOut,
                                 bool &sigValidOut,
                                 std::string &errorOut) {
    sigCheckedOut = false;
    sigValidOut = false;
    errorOut.clear();

    if (token.rfind("QSL1.", 0) != 0) {
        errorOut = "Invalid token prefix (expected QSL1.<payload>.<signature>).";
        return false;
    }
    const size_t dot1 = 4;
    const size_t dot2 = token.find('.', dot1 + 1);
    if (dot2 == std::string::npos || token.find('.', dot2 + 1) != std::string::npos) {
        errorOut = "Malformed QSL1 segment structure.";
        return false;
    }
    const std::string payloadB64 = token.substr(dot1 + 1, dot2 - (dot1 + 1));
    const std::string sigB64 = token.substr(dot2 + 1);

    std::vector<uint8_t> payloadBytes;
    std::vector<uint8_t> sigBytes;
    if (!base64UrlDecode(payloadB64, payloadBytes) || !base64UrlDecode(sigB64, sigBytes)) {
        errorOut = "Failed to Base64URL-decode license token.";
        return false;
    }
    if (!parseJson(std::string(payloadBytes.begin(), payloadBytes.end()), payloadOut) ||
        payloadOut.type != JsonValue::Type::Object) {
        errorOut = "Malformed license payload JSON.";
        return false;
    }
    if (!pubHex.empty()) {
        sigCheckedOut = true;
        const std::vector<uint8_t> pubBytes = hexToBytes(trimStr(pubHex));
        if (pubBytes.size() != 32) {
            errorOut = "Public key must be 32-byte Ed25519 raw hex (64 hex chars).";
            return false;
        }
        sigValidOut = verifyEd25519Raw(pubBytes, "QSL1." + payloadB64, sigBytes);
        if (!sigValidOut) {
            errorOut = "Ed25519 signature verification FAILED.";
            return false;
        }
    }
    return true;
}

void printUsage() {
    std::cout << "Quesail Offline/Online License Signer (Private Admin Tool)\n"
              << "Usage:\n"
              << "  quesail-license-signer --keygen <prefix>\n"
              << "  quesail-license-signer --sign --privkey <hex_file> "
                 "[--request <QREQ-...> | --request-file <request.qreq>] "
                 "[--lic-id <id>] [--customer <name>] [--plan <pro|team_pro|enterprise>] "
                 "[--seats <n>] [--days <n>] [--mode <offline|online>] "
                 "[--features <csv>] [--format <qlic|raw|json>] [--out <license.qlic>]\n"
              << "  quesail-license-signer --inspect <file.qreq|file.qlic|file.qdeact> [--pubkey <pub_hex_file>]\n"
              << "  quesail-license-signer --verify <file.qlic> --pubkey <pub_hex_file>\n";
}

} // namespace

int main(int argc, char **argv) {
#ifndef QUESAIL_HAS_OPENSSL
    std::cerr << "OpenSSL is required for Ed25519 keygen, signing and verification.\n";
    return 1;
#else
    if (argc < 2) {
        printUsage();
        return 1;
    }
    const std::string cmd = argv[1];
    if (cmd == "--keygen") {
        const std::string prefix = (argc >= 3) ? argv[2] : "quesail_ed25519";
        EVP_PKEY *pkey = nullptr;
        EVP_PKEY_CTX *pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
        if (!pctx || EVP_PKEY_keygen_init(pctx) <= 0 || EVP_PKEY_keygen(pctx, &pkey) <= 0 || !pkey) {
            std::cerr << "Failed to generate Ed25519 keypair.\n";
            if (pctx) EVP_PKEY_CTX_free(pctx);
            return 1;
        }
        uint8_t privRaw[32] = {};
        uint8_t pubRaw[32] = {};
        size_t privLen = sizeof(privRaw);
        size_t pubLen = sizeof(pubRaw);
        EVP_PKEY_get_raw_private_key(pkey, privRaw, &privLen);
        EVP_PKEY_get_raw_public_key(pkey, pubRaw, &pubLen);
        EVP_PKEY_free(pkey);
        EVP_PKEY_CTX_free(pctx);

        const std::string privHex = bytesToHex(privRaw, privLen);
        const std::string pubHex = bytesToHex(pubRaw, pubLen);
        if (!writeFile(prefix + ".priv.hex", privHex + "\n") ||
            !writeFile(prefix + ".pub.hex", pubHex + "\n")) {
            std::cerr << "Failed to write key files.\n";
            return 1;
        }
        std::cout << "Generated Ed25519 keypair:\n"
                  << "  Private (KEEP SECRET!): " << prefix << ".priv.hex\n"
                  << "  Public (pass -DQUESAIL_PRO_LICENSE_PUBKEY_HEX=...): " << pubHex << "\n";
        return 0;
    }

    if (cmd == "--inspect" || cmd == "--verify") {
        if (argc < 3) {
            printUsage();
            return 1;
        }
        const std::string targetPath = argv[2];
        std::string pubPath;
        for (int i = 3; i < argc; ++i) {
            if (std::string(argv[i]) == "--pubkey" && i + 1 < argc)
                pubPath = argv[++i];
        }
        if (cmd == "--verify" && pubPath.empty()) {
            std::cerr << "--verify requires --pubkey <pub_hex_file>.\n";
            return 1;
        }

        std::string content;
        if (!readFile(targetPath, content)) {
            std::cerr << "Failed to read file: " << targetPath << "\n";
            return 1;
        }
        std::string pubHex;
        if (!pubPath.empty()) {
            if (!readFile(pubPath, pubHex)) {
                std::cerr << "Failed to read --pubkey file: " << pubPath << "\n";
                return 1;
            }
            pubHex = trimStr(pubHex);
        }

        const std::string licToken = extractLicenseToken(content);
        if (!licToken.empty() && licToken.rfind("QSL1.", 0) == 0) {
            JsonValue payload;
            bool sigChecked = false;
            bool sigValid = false;
            std::string err;
            const bool ok = verifyLicenseTokenWithPubHex(licToken, pubHex, payload, sigChecked, sigValid, err);
            if (!ok) {
                std::cerr << err << "\n";
                return 1;
            }
            auto strField = [&](const char *k) {
                return payload.field(k) ? payload.field(k)->asString() : std::string{};
            };
            auto intField = [&](const char *k) {
                return payload.field(k) ? payload.field(k)->asInt(0) : int64_t{0};
            };
            std::cout << "Type:        Quesail License (.qlic)\n"
                      << "License ID:  " << strField("lic_id") << "\n"
                      << "Customer:    " << strField("customer") << "\n"
                      << "Plan:        " << strField("plan") << "\n"
                      << "Mode:        " << strField("mode") << "\n"
                      << "Machine FP:  " << strField("machine_fp") << "\n"
                      << "Issued UTC:  " << formatUtcTimestamp(intField("issued_at")) << "\n"
                      << "Expires UTC: " << formatUtcTimestamp(intField("expires_at")) << "\n";
            if (const auto *lim = payload.field("limits")) {
                if (const auto *s = lim->field("max_seats"))
                    std::cout << "Max Seats:   " << s->asInt(1) << "\n";
            }
            if (sigChecked)
                std::cout << "Signature:   VALID (Ed25519)\n";
            return 0;
        }

        if (cmd == "--verify") {
            std::cerr << "No QSL1 license token found in " << targetPath << "\n";
            return 1;
        }

        const std::string deactCode = [&]() {
            if (!trimStr(content).empty() && trimStr(content).front() == '{') {
                JsonValue env;
                if (parseJson(trimStr(content), env)) {
                    if (const auto *r = env.field("receipt_code"))
                        return trimStr(r->asString());
                }
            }
            return extractPrefixedToken(content, "QDEACT-1-");
        }();
        if (!deactCode.empty()) {
            const size_t dotPos = deactCode.find('.');
            const std::string b64 = (dotPos == std::string::npos)
                                        ? deactCode.substr(9)
                                        : deactCode.substr(9, dotPos - 9);
            std::vector<uint8_t> raw;
            JsonValue rec;
            if (!base64UrlDecode(b64, raw) ||
                !parseJson(std::string(raw.begin(), raw.end()), rec) ||
                rec.type != JsonValue::Type::Object) {
                std::cerr << "Malformed QDEACT receipt.\n";
                return 1;
            }
            std::cout << "Type:           Quesail Deactivation Receipt (.qdeact)\n"
                      << "License ID:     " << (rec.field("lic_id") ? rec.field("lic_id")->asString() : "") << "\n"
                      << "Machine FP:     " << (rec.field("machine_fp") ? rec.field("machine_fp")->asString() : "") << "\n"
                      << "Deactivated UTC:" << " "
                      << formatUtcTimestamp(rec.field("deactivated_at") ? rec.field("deactivated_at")->asInt(0) : 0) << "\n";
            return 0;
        }

        const ParsedRequestInfo req = parseRequestInput(content, false);
        if (req.ok) {
            std::cout << "Type:         Quesail Activation Request (.qreq)\n"
                      << "Machine FP:   " << req.machineFp << "\n"
                      << "Platform:     " << (req.platform.empty() ? "unknown" : req.platform) << "\n";
            if (!req.hostname.empty())
                std::cout << "Hostname:     " << req.hostname << "\n";
            if (!req.appVersion.empty())
                std::cout << "App Version:  " << req.appVersion << "\n";
            if (!req.createdAt.empty())
                std::cout << "Created At:   " << req.createdAt << "\n";
            return 0;
        }

        std::cerr << "Unrecognized Quesail activation/license/receipt file: " << targetPath << "\n";
        return 1;
    }

    if (cmd != "--sign") {
        printUsage();
        return 1;
    }

    std::string privPath;
    std::string requestCode;
    std::string requestFilePath;
    std::string licId = "LIC-" + std::to_string(std::time(nullptr));
    std::string customer = "Licensed Customer";
    std::string plan = "team_pro";
    std::string mode = "offline";
    std::string featuresCsv = "doc_export_unlimited,migration_unlimited,collab";
    std::string format;
    std::string outPath;
    int64_t seats = 5;
    int64_t days = 365;

    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        auto nextVal = [&](std::string &dst) {
            if (i + 1 < argc)
                dst = argv[++i];
        };
        if (arg == "--privkey") nextVal(privPath);
        else if (arg == "--request") nextVal(requestCode);
        else if (arg == "--request-file") nextVal(requestFilePath);
        else if (arg == "--lic-id") nextVal(licId);
        else if (arg == "--customer") nextVal(customer);
        else if (arg == "--plan") nextVal(plan);
        else if (arg == "--mode") nextVal(mode);
        else if (arg == "--features") nextVal(featuresCsv);
        else if (arg == "--format") nextVal(format);
        else if (arg == "--out") nextVal(outPath);
        else if (arg == "--seats" && i + 1 < argc) seats = std::strtoll(argv[++i], nullptr, 10);
        else if (arg == "--days" && i + 1 < argc) days = std::strtoll(argv[++i], nullptr, 10);
    }

    if (format.empty())
        format = outPath.empty() ? "raw" : "qlic";
    if (format != "qlic" && format != "raw" && format != "json") {
        std::cerr << "Unsupported --format (expected qlic, raw, or json): " << format << "\n";
        return 1;
    }

    std::string privHex;
    if (privPath.empty() || !readFile(privPath, privHex)) {
        std::cerr << "Missing or unreadable --privkey file.\n";
        return 1;
    }
    privHex = trimStr(privHex);
    const std::vector<uint8_t> privBytes = hexToBytes(privHex);
    if (privBytes.size() != 32) {
        std::cerr << "Private key must be 32-byte Ed25519 raw hex (64 hex chars).\n";
        return 1;
    }

    std::string machineFp;
    if (!requestFilePath.empty()) {
        const ParsedRequestInfo info = parseRequestInput(requestFilePath, true);
        if (!info.ok) {
            std::cerr << info.error << "\n";
            return 1;
        }
        machineFp = info.machineFp;
    } else if (!requestCode.empty()) {
        const ParsedRequestInfo info = parseRequestInput(requestCode, false);
        if (!info.ok) {
            std::cerr << info.error << "\n";
            return 1;
        }
        machineFp = info.machineFp;
    }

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

    JsonValue featsArr;
    featsArr.type = JsonValue::Type::Array;
    {
        std::stringstream ss(featuresCsv);
        std::string tok;
        while (std::getline(ss, tok, ',')) {
            const std::string t = trimStr(tok);
            if (!t.empty())
                featsArr.arrVal.push_back(mkStr(t));
        }
    }

    JsonValue limObj;
    limObj.type = JsonValue::Type::Object;
    limObj.objVal["max_seats"] = mkInt(seats);
    limObj.objVal["pdf_max_pages"] = mkInt(-1);
    limObj.objVal["assessment_max_pages"] = mkInt(-1);
    limObj.objVal["migration_max_tables"] = mkInt(-1);
    limObj.objVal["migration_max_bytes"] = mkInt(-1);

    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    const int64_t expiresAt = now + days * 86400LL;
    JsonValue payload;
    payload.type = JsonValue::Type::Object;
    payload.objVal["v"] = mkInt(1);
    payload.objVal["lic_id"] = mkStr(licId);
    payload.objVal["plan"] = mkStr(plan);
    payload.objVal["customer"] = mkStr(customer);
    payload.objVal["mode"] = mkStr(mode);
    payload.objVal["machine_fp"] = mkStr(machineFp);
    payload.objVal["issued_at"] = mkInt(now);
    payload.objVal["not_before"] = mkInt(now - 300);
    payload.objVal["expires_at"] = mkInt(expiresAt);
    payload.objVal["features"] = std::move(featsArr);
    payload.objVal["limits"] = std::move(limObj);

    const std::string payloadStr = dumpJson(payload);
    const std::string payloadB64 = base64UrlEncode(std::vector<uint8_t>(payloadStr.begin(), payloadStr.end()));
    const std::string signedMsg = "QSL1." + payloadB64;

    EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, privBytes.data(), privBytes.size());
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    std::vector<uint8_t> sig(64);
    size_t sigLen = sig.size();
    const bool ok = pkey && ctx && EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, pkey) == 1 &&
                    EVP_DigestSign(ctx, sig.data(), &sigLen,
                                   reinterpret_cast<const unsigned char *>(signedMsg.data()), signedMsg.size()) == 1;
    if (ctx) EVP_MD_CTX_free(ctx);
    if (pkey) EVP_PKEY_free(pkey);
    if (!ok) {
        std::cerr << "Ed25519 signing failed.\n";
        return 1;
    }
    sig.resize(sigLen);
    const std::string token = signedMsg + "." + base64UrlEncode(sig);

    std::string rendered;
    if (format == "json") {
        JsonValue env;
        env.type = JsonValue::Type::Object;
        env.objVal["format"] = mkStr("quesail-license");
        env.objVal["version"] = mkInt(1);
        env.objVal["lic_id"] = mkStr(licId);
        env.objVal["customer"] = mkStr(customer);
        env.objVal["plan"] = mkStr(plan);
        env.objVal["mode"] = mkStr(mode);
        env.objVal["seats"] = mkInt(seats);
        env.objVal["machine_fp"] = mkStr(machineFp);
        env.objVal["expires_at"] = mkStr(formatUtcTimestamp(expiresAt));
        env.objVal["token"] = mkStr(token);
        rendered = dumpJson(env) + "\n";
    } else if (format == "qlic") {
        std::ostringstream out;
        out << "# Quesail Commercial License\n"
            << "# License-ID: " << licId << "\n"
            << "# Customer: " << customer << "\n"
            << "# Plan: " << plan << "\n"
            << "# Seats: " << seats << "\n"
            << "# Mode: " << mode << "\n"
            << "# Expires-UTC: " << formatUtcTimestamp(expiresAt) << "\n"
            << "# Machine-FP: " << machineFp << "\n"
            << token << "\n";
        rendered = out.str();
    } else {
        rendered = token + "\n";
    }

    if (!outPath.empty()) {
        if (!writeFile(outPath, rendered)) {
            std::cerr << "Failed to write " << outPath << "\n";
            return 1;
        }
        std::cout << "Wrote signed license (" << format << ") to " << outPath << "\n";
    } else {
        std::cout << rendered;
    }
    return 0;
#endif
}
