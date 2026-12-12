#include "common/host_guard.hpp"

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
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
    out << content;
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

void printUsage() {
    std::cout << "Quesail Offline/Online License Signer (Private Admin Tool)\n"
              << "Usage:\n"
              << "  quesail-license-signer --keygen <prefix>\n"
              << "  quesail-license-signer --sign --privkey <hex_file> [--request <QREQ-...>] "
                 "[--lic-id <id>] [--customer <name>] [--plan <pro|team_pro|enterprise>] "
                 "[--seats <n>] [--days <n>] [--mode <offline|online>] "
                 "[--features <csv>] [--out <license.qlic>]\n";
}

} // namespace

int main(int argc, char **argv) {
#ifndef QUESAIL_HAS_OPENSSL
    std::cerr << "OpenSSL is required for Ed25519 keygen and signing.\n";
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
                  << "  Public (embed in license_core.cpp): " << pubHex << "\n";
        return 0;
    }

    if (cmd != "--sign") {
        printUsage();
        return 1;
    }

    std::string privPath;
    std::string requestCode;
    std::string licId = "LIC-" + std::to_string(std::time(nullptr));
    std::string customer = "Licensed Customer";
    std::string plan = "team_pro";
    std::string mode = "offline";
    std::string featuresCsv = "doc_export_unlimited,migration_unlimited,collab";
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
        else if (arg == "--lic-id") nextVal(licId);
        else if (arg == "--customer") nextVal(customer);
        else if (arg == "--plan") nextVal(plan);
        else if (arg == "--mode") nextVal(mode);
        else if (arg == "--features") nextVal(featuresCsv);
        else if (arg == "--out") nextVal(outPath);
        else if (arg == "--seats" && i + 1 < argc) seats = std::strtoll(argv[++i], nullptr, 10);
        else if (arg == "--days" && i + 1 < argc) days = std::strtoll(argv[++i], nullptr, 10);
    }

    std::string privHex;
    if (privPath.empty() || !readFile(privPath, privHex)) {
        std::cerr << "Missing or unreadable --privkey file.\n";
        return 1;
    }
    while (!privHex.empty() && std::isspace(static_cast<unsigned char>(privHex.back())))
        privHex.pop_back();
    const std::vector<uint8_t> privBytes = hexToBytes(privHex);
    if (privBytes.size() != 32) {
        std::cerr << "Private key must be 32-byte Ed25519 raw hex (64 hex chars).\n";
        return 1;
    }

    std::string machineFp;
    if (!requestCode.empty()) {
        if (requestCode.rfind("QREQ-1-", 0) != 0) {
            std::cerr << "Invalid QREQ-1-... machine request code.\n";
            return 1;
        }
        std::vector<uint8_t> reqRaw;
        if (!base64UrlDecode(requestCode.substr(7), reqRaw)) {
            std::cerr << "Failed to decode machine request code.\n";
            return 1;
        }
        JsonValue reqJson;
        if (!parseJson(std::string(reqRaw.begin(), reqRaw.end()), reqJson) || !reqJson.field("machine_fp")) {
            std::cerr << "Malformed machine request payload.\n";
            return 1;
        }
        machineFp = reqJson.field("machine_fp")->asString();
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
            if (!tok.empty())
                featsArr.arrVal.push_back(mkStr(tok));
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
    payload.objVal["expires_at"] = mkInt(now + days * 86400LL);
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
    if (!outPath.empty()) {
        if (!writeFile(outPath, token + "\n")) {
            std::cerr << "Failed to write " << outPath << "\n";
            return 1;
        }
        std::cout << "Wrote signed license to " << outPath << "\n";
    } else {
        std::cout << token << "\n";
    }
    return 0;
#endif
}
