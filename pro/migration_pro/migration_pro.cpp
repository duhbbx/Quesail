#include "host_guard.hpp"
#include "license_core.hpp"
#include "quesail/pro_abi/quesail_pro_abi.h"

#include <QString>

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace {

using namespace quesail::pro_internal;

constexpr int64_t kFreeMaxTables = 100;
constexpr int64_t kFreeMaxBytes = 500LL * 1024LL * 1024LL;

struct ActiveMeter {
    int64_t tableCount = 0;
    int64_t totalBytes = 0;
    bool unlimited = false;
};

std::mutex &meterMutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<uint64_t, ActiveMeter> &activeMeters() {
    static std::unordered_map<uint64_t, ActiveMeter> m;
    return m;
}

std::atomic<uint64_t> gNextMeterId{1};

void migFreeString(char *s) {
    freeCString(s);
}

QuesailProStatus licMachineRequest(QuesailProSession *session, char **outRequestCode) {
    if (outRequestCode) *outRequestCode = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    if (!outRequestCode)
        return QS_PRO_ERR_INVALID_ARG;
    setOutString(outRequestCode, buildMachineRequestCode());
    return QS_PRO_OK;
}

QuesailProStatus licActivate(QuesailProSession *session,
                             const char *storageDir,
                             const char *tokenOrPathUtf8,
                             char **outStatusJson,
                             char **outErr) {
    if (outStatusJson) *outStatusJson = nullptr;
    if (outErr) *outErr = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK) {
        setOutString(outErr, "会话无效或未经过宿主校验。");
        return st;
    }
    if (!storageDir || !tokenOrPathUtf8) {
        setOutString(outErr, "激活参数无效。");
        return QS_PRO_ERR_INVALID_ARG;
    }
    std::string err;
    const LicenseEvaluation eval = activateLicenseInput(session, storageDir, tokenOrPathUtf8, err);
    if (outStatusJson)
        setOutString(outStatusJson, licenseEvaluationToJson(eval));
    if (!eval.active) {
        setOutString(outErr, err.empty() ? eval.errorMessage : err);
        return eval.errorStatus != QS_PRO_OK ? eval.errorStatus : QS_PRO_ERR_LICENSE_INVALID_SIGNATURE;
    }
    return QS_PRO_OK;
}

QuesailProStatus licDeactivate(QuesailProSession *session,
                               const char *storageDir,
                               char **outReceiptCode,
                               char **outErr) {
    if (outReceiptCode) *outReceiptCode = nullptr;
    if (outErr) *outErr = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    if (!storageDir || !outReceiptCode)
        return QS_PRO_ERR_INVALID_ARG;

    std::string receipt;
    std::string err;
    if (!deactivateStoredLicense(session, storageDir, receipt, err)) {
        setOutString(outErr, err);
        return QS_PRO_ERR_INVALID_ARG;
    }
    setOutString(outReceiptCode, receipt);
    return QS_PRO_OK;
}

QuesailProStatus licStatusJson(QuesailProSession *session,
                               const char *storageDir,
                               char **outStatusJson) {
    if (outStatusJson) *outStatusJson = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    if (!outStatusJson)
        return QS_PRO_ERR_INVALID_ARG;
    const LicenseEvaluation eval = evaluateStoredLicense(session, storageDir ? storageDir : "");
    setOutString(outStatusJson, licenseEvaluationToJson(eval));
    return QS_PRO_OK;
}

QuesailProStatus migCheckPlanLimits(QuesailProSession *session,
                                      const char *storageDir,
                                      int64_t tableCount,
                                      int64_t estimatedBytes,
                                      char **outErr) {
    if (outErr) *outErr = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK) {
        setOutString(outErr, "迁移会话校验失败。");
        return st;
    }
    const LicenseEvaluation eval = evaluateStoredLicense(session, storageDir ? storageDir : "");
    if (eval.hasFeature("migration_unlimited"))
        return QS_PRO_OK;

    if (tableCount > kFreeMaxTables) {
        setOutString(outErr,
                     QStringLiteral("免费版单次数据迁移最多支持 %1 张表（当前选中 %2 张），请缩减迁移范围或激活商业版。")
                         .arg(kFreeMaxTables)
                         .arg(tableCount)
                         .toStdString());
        return QS_PRO_ERR_LICENSE_TABLE_LIMIT;
    }
    if (estimatedBytes > kFreeMaxBytes) {
        const double mb = static_cast<double>(estimatedBytes) / (1024.0 * 1024.0);
        setOutString(outErr,
                     QStringLiteral("免费版单次数据迁移上限为 500 MB（当前预估 %1 MB），请分批迁移或激活商业版。")
                         .arg(mb, 0, 'f', 1)
                         .toStdString());
        return QS_PRO_ERR_LICENSE_DATA_LIMIT;
    }
    return QS_PRO_OK;
}

QuesailProStatus migMeterBegin(QuesailProSession *session,
                               const char *storageDir,
                               int64_t tableCount,
                               uint64_t *outMeterId,
                               char **outErr) {
    if (outMeterId) *outMeterId = 0;
    if (outErr) *outErr = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    if (!outMeterId)
        return QS_PRO_ERR_INVALID_ARG;

    const LicenseEvaluation eval = evaluateStoredLicense(session, storageDir ? storageDir : "");
    const bool unlimited = eval.hasFeature("migration_unlimited");
    if (!unlimited && tableCount > kFreeMaxTables) {
        setOutString(outErr,
                     QStringLiteral("免费版单次迁移上限为 %1 张表（当前 %2 张），已中止执行并建议激活商业版。")
                         .arg(kFreeMaxTables)
                         .arg(tableCount)
                         .toStdString());
        return QS_PRO_ERR_LICENSE_TABLE_LIMIT;
    }

    const uint64_t id = gNextMeterId.fetch_add(1);
    {
        std::lock_guard<std::mutex> lock(meterMutex());
        activeMeters()[id] = ActiveMeter{tableCount, 0, unlimited};
    }
    *outMeterId = id;
    return QS_PRO_OK;
}

QuesailProStatus migMeterRecordBytes(QuesailProSession *session,
                                     const char *storageDir,
                                     uint64_t meterId,
                                     int64_t deltaBytes,
                                     char **outErr) {
    if (outErr) *outErr = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    (void)storageDir;

    std::lock_guard<std::mutex> lock(meterMutex());
    const auto it = activeMeters().find(meterId);
    if (it == activeMeters().end())
        return QS_PRO_ERR_SESSION_INVALID;
    if (deltaBytes > 0)
        it->second.totalBytes += deltaBytes;
    if (!it->second.unlimited && it->second.totalBytes > kFreeMaxBytes) {
        const double mb = static_cast<double>(it->second.totalBytes) / (1024.0 * 1024.0);
        setOutString(outErr,
                     QStringLiteral("运行期累计迁移数据量已达 %1 MB，超出免费版 500 MB 上限，请激活商业版后继续。")
                         .arg(mb, 0, 'f', 1)
                         .toStdString());
        return QS_PRO_ERR_LICENSE_DATA_LIMIT;
    }
    return QS_PRO_OK;
}

QuesailProStatus migMeterEnd(QuesailProSession *session, uint64_t meterId) {
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    std::lock_guard<std::mutex> lock(meterMutex());
    activeMeters().erase(meterId);
    return QS_PRO_OK;
}

QuesailProStatus collabCheckAccess(QuesailProSession *session,
                                   const char *storageDir,
                                   char **outErr) {
    if (outErr) *outErr = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK) {
        setOutString(outErr, "团队协作会话校验失败。");
        return st;
    }
    const LicenseEvaluation eval = evaluateStoredLicense(session, storageDir ? storageDir : "");
    if (eval.hasFeature("collab"))
        return QS_PRO_OK;

    if (eval.errorStatus != QS_PRO_OK && !eval.errorMessage.empty()) {
        setOutString(outErr, eval.errorMessage);
        return eval.errorStatus;
    }
    setOutString(outErr, "团队工作区同步与协作功能属于 Quesail 商业版特性，请激活商业版凭据后使用。");
    return QS_PRO_ERR_LICENSE_REQUIRED;
}

QuesailProStatus licInspect(QuesailProSession *session,
                            const char *storageDir,
                            const char *tokenOrPathUtf8,
                            char **outStatusJson,
                            char **outErr) {
    if (outStatusJson) *outStatusJson = nullptr;
    if (outErr) *outErr = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK) {
        setOutString(outErr, "会话无效或未经过宿主校验。");
        return st;
    }
    if (!tokenOrPathUtf8) {
        setOutString(outErr, "预检参数无效。");
        return QS_PRO_ERR_INVALID_ARG;
    }
    std::string err;
    const LicenseEvaluation eval = inspectLicenseInput(session, storageDir ? storageDir : "", tokenOrPathUtf8, err);
    if (outStatusJson)
        setOutString(outStatusJson, licenseEvaluationToJson(eval));
    if (!eval.active) {
        setOutString(outErr, err.empty() ? eval.errorMessage : err);
        return eval.errorStatus != QS_PRO_OK ? eval.errorStatus : QS_PRO_ERR_LICENSE_INVALID_SIGNATURE;
    }
    return QS_PRO_OK;
}

const QuesailMigrationProApiV1 kMigrationProApi = {
    QUESAIL_PRO_ABI_VERSION,
    &migFreeString,
    &licMachineRequest,
    &licActivate,
    &licDeactivate,
    &licStatusJson,
    &migCheckPlanLimits,
    &migMeterBegin,
    &migMeterRecordBytes,
    &migMeterEnd,
    &collabCheckAccess,
    &licInspect,
};

} // namespace

extern "C" QUESAIL_PRO_EXPORT QuesailProStatus quesail_migration_pro_bootstrap(uint32_t requested_abi,
                                                                                const char *host_context_json,
                                                                                QuesailProSession **out_session,
                                                                                const QuesailMigrationProApiV1 **out_api) {
    if (!out_api)
        return QS_PRO_ERR_INVALID_ARG;
    *out_api = nullptr;
    const QuesailProStatus st = verifyHostAndCreateSession(requested_abi, host_context_json, out_session);
    if (st != QS_PRO_OK)
        return st;
    *out_api = &kMigrationProApi;
    return QS_PRO_OK;
}
