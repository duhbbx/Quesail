// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "quesail/database.hpp"
#include "quesail/driver_plugin_abi.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>

#include <algorithm>
#include <cstring>
#include <exception>
#include <memory>

namespace quesail {
std::unique_ptr<Database> connectMySql(const ConnectionProfile &profile);
void changeMySqlExpiredPasswordNative(const ConnectionProfile &profile,
                                      const QString &oldPassword,
                                      const QString &newPassword);
} // namespace quesail

namespace {

void copyUtf8(const QString &text, char *buf, size_t cap) {
    if (!buf || cap == 0)
        return;
    const QByteArray utf8 = text.toUtf8();
    const size_t n = std::min<size_t>(size_t(utf8.size()), cap - 1);
    std::memcpy(buf, utf8.constData(), n);
    buf[n] = '\0';
}

const char *const kSupportedDrivers[] = {
    "mysql",
    "mariadb",
    "tidb",
    "oceanbase",
    "polardb-mysql",
    "doris",
    "starrocks",
    "greatsql",
    "goldendb",
    "tdsql",
    "dolt",
    "custom-mysql",
};

void *mysqlCreateDatabase(const void *profilePtr, char *errorBuf, size_t errorBufSize) {
    if (!profilePtr) {
        copyUtf8(QStringLiteral("Null ConnectionProfile pointer"), errorBuf, errorBufSize);
        return nullptr;
    }
    try {
        const auto *profile = static_cast<const quesail::ConnectionProfile *>(profilePtr);
        std::unique_ptr<quesail::Database> db = quesail::connectMySql(*profile);
        return db.release();
    } catch (const std::exception &e) {
        copyUtf8(QString::fromUtf8(e.what()), errorBuf, errorBufSize);
        return nullptr;
    } catch (...) {
        copyUtf8(QStringLiteral("Unknown error opening MySQL connection"), errorBuf, errorBufSize);
        return nullptr;
    }
}

void mysqlDestroyDatabase(void *dbInstance) {
    delete static_cast<quesail::Database *>(dbInstance);
}

int mysqlInvokeHook(const char *hookName,
                    const void *argPtr,
                    char *outBuf,
                    size_t outBufSize,
                    char *errorBuf,
                    size_t errorBufSize) {
    if (!hookName)
        return 0;
    try {
        if (std::strcmp(hookName, "isAvailable") == 0) {
            copyUtf8(QStringLiteral("1"), outBuf, outBufSize);
            return 1;
        }
        if (std::strcmp(hookName, "changeExpiredPassword") == 0) {
            if (!argPtr) {
                copyUtf8(QStringLiteral("Null expired password args"), errorBuf, errorBufSize);
                return 0;
            }
            const auto *args = static_cast<const QuesailExpiredPasswordHookArgs *>(argPtr);
            if (!args->connectionProfilePtr) {
                copyUtf8(QStringLiteral("Null ConnectionProfile pointer"), errorBuf, errorBufSize);
                return 0;
            }
            const auto *profile = static_cast<const quesail::ConnectionProfile *>(args->connectionProfilePtr);
            const QString oldPwd = args->oldPasswordUtf8 ? QString::fromUtf8(args->oldPasswordUtf8) : QString{};
            const QString newPwd = args->newPasswordUtf8 ? QString::fromUtf8(args->newPasswordUtf8) : QString{};
            quesail::changeMySqlExpiredPasswordNative(*profile, oldPwd, newPwd);
            return 1;
        }
    } catch (const std::exception &e) {
        copyUtf8(QString::fromUtf8(e.what()), errorBuf, errorBufSize);
        return 0;
    } catch (...) {
        copyUtf8(QStringLiteral("Unknown MySQL plugin hook error"), errorBuf, errorBufSize);
        return 0;
    }
    return 0;
}

const QuesailDriverPluginDescriptor kDescriptor = {
    QUESAIL_DRIVER_PLUGIN_ABI_VERSION,
    uint32_t(sizeof(QuesailDriverPluginDescriptor)),
    "quesail.driver.mysql",
    "MySQL Family Native Driver (libmysqlclient)",
    "1.0.0",
    kSupportedDrivers,
    sizeof(kSupportedDrivers) / sizeof(kSupportedDrivers[0]),
    &mysqlCreateDatabase,
    &mysqlDestroyDatabase,
    &mysqlInvokeHook,
};

} // namespace

QUESAIL_DRIVER_PLUGIN_EXPORT const QuesailDriverPluginDescriptor *quesail_driver_plugin_entry_v1() {
    return &kDescriptor;
}
