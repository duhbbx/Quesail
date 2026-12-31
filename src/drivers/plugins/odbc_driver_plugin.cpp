// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_plugin_abi.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>

#include <cstring>
#include <exception>
#include <memory>

namespace quesail {
QString microsoftOdbcDriver(SqlServerOdbcDriver);
std::unique_ptr<Database> connectSqlServer(const ConnectionProfile &p);
void changeSqlServerExpiredPasswordOdbc(const ConnectionProfile &p,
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

const char *const kSupportedDrivers[] = {"sqlserver"};

void *odbcCreateDatabase(const void *profilePtr, char *errorBuf, size_t errorBufSize) {
    if (!profilePtr) {
        copyUtf8(QStringLiteral("Null ConnectionProfile pointer"), errorBuf, errorBufSize);
        return nullptr;
    }
    try {
        const auto *profile = static_cast<const quesail::ConnectionProfile *>(profilePtr);
        std::unique_ptr<quesail::Database> db = quesail::connectSqlServer(*profile);
        return db.release();
    } catch (const std::exception &e) {
        copyUtf8(QString::fromUtf8(e.what()), errorBuf, errorBufSize);
        return nullptr;
    } catch (...) {
        copyUtf8(QStringLiteral("Unknown error opening SQL Server ODBC connection"), errorBuf, errorBufSize);
        return nullptr;
    }
}

void odbcDestroyDatabase(void *dbInstance) {
    delete static_cast<quesail::Database *>(dbInstance);
}

int odbcInvokeHook(const char *hookName,
                   const void *argPtr,
                   char *outBuf,
                   size_t outBufSize,
                   char *errorBuf,
                   size_t errorBufSize) {
    if (!hookName)
        return 0;
    try {
        if (std::strcmp(hookName, "isAvailable") == 0) {
            const QString driver = quesail::microsoftOdbcDriver(quesail::SqlServerOdbcDriver::Automatic);
            copyUtf8(driver.isEmpty() ? QStringLiteral("0") : QStringLiteral("1"), outBuf, outBufSize);
            return driver.isEmpty() ? 0 : 1;
        }
        if (std::strcmp(hookName, "odbcDriverName") == 0) {
            const auto preferred = argPtr
                ? static_cast<quesail::SqlServerOdbcDriver>(*static_cast<const int *>(argPtr))
                : quesail::SqlServerOdbcDriver::Automatic;
            const QString driver = quesail::microsoftOdbcDriver(preferred);
            copyUtf8(driver, outBuf, outBufSize);
            return driver.isEmpty() ? 0 : 1;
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
            quesail::changeSqlServerExpiredPasswordOdbc(*profile, oldPwd, newPwd);
            return 1;
        }
    } catch (const std::exception &e) {
        copyUtf8(QString::fromUtf8(e.what()), errorBuf, errorBufSize);
        return 0;
    } catch (...) {
        copyUtf8(QStringLiteral("Unknown ODBC plugin hook error"), errorBuf, errorBufSize);
        return 0;
    }
    return 0;
}

const QuesailDriverPluginDescriptor kDescriptor = {
    QUESAIL_DRIVER_PLUGIN_ABI_VERSION,
    uint32_t(sizeof(QuesailDriverPluginDescriptor)),
    "quesail.driver.odbc",
    "Microsoft ODBC Driver (SQL Server)",
    "1.0.0",
    kSupportedDrivers,
    sizeof(kSupportedDrivers) / sizeof(kSupportedDrivers[0]),
    &odbcCreateDatabase,
    &odbcDestroyDatabase,
    &odbcInvokeHook,
};

} // namespace

QUESAIL_DRIVER_PLUGIN_EXPORT const QuesailDriverPluginDescriptor *quesail_driver_plugin_entry_v1() {
    return &kDescriptor;
}
