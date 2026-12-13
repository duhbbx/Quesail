#pragma once

#include "host_guard.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace quesail::pro_internal {

struct LicenseLimits {
    int64_t maxSeats = 1;
    int64_t pdfMaxPages = 100;
    int64_t assessmentMaxPages = 50;
    int64_t migrationMaxTables = 100;
    int64_t migrationMaxBytes = 500LL * 1024LL * 1024LL;
};

struct LicenseEvaluation {
    bool active = false;
    QuesailProStatus errorStatus = QS_PRO_OK;
    std::string errorMessage;
    std::string licenseId;
    std::string plan = "community";
    std::string customer;
    std::string mode = "community"; // "community" | "offline" | "online"
    std::vector<std::string> features;
    LicenseLimits limits;
    int64_t issuedAt = 0;
    int64_t notBefore = 0;
    int64_t expiresAt = 0;
    int64_t remainingDays = 0;
    bool clockRollbackDetected = false;
    std::string machineFp;

    bool hasFeature(std::string_view feat) const;
};

std::string platformTag();
std::string machineFingerprintHex();
std::string buildMachineRequestCode();
std::string extractLicenseToken(std::string_view rawContent);
bool verifyEd25519Raw(const std::vector<uint8_t> &pubKeyRaw,
                      std::string_view message,
                      const std::vector<uint8_t> &signatureRaw);

LicenseEvaluation evaluateTokenString(QuesailProSession *session,
                                        std::string_view storageDir,
                                        std::string_view tokenText,
                                        bool updateClockFile = true);

LicenseEvaluation inspectLicenseInput(QuesailProSession *session,
                                        std::string_view storageDir,
                                        std::string_view tokenOrFilePath,
                                        std::string &errorOut);

LicenseEvaluation evaluateStoredLicense(QuesailProSession *session,
                                        std::string_view storageDir);

LicenseEvaluation activateLicenseInput(QuesailProSession *session,
                                       std::string_view storageDir,
                                       std::string_view tokenOrFilePath,
                                       std::string &errorOut);

bool deactivateStoredLicense(QuesailProSession *session,
                             std::string_view storageDir,
                             std::string &receiptOut,
                             std::string &errorOut);

std::string licenseEvaluationToJson(const LicenseEvaluation &eval);

} // namespace quesail::pro_internal
