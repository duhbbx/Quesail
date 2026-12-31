// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "quesail/database.hpp"
#include "quesail/driver_plugin_abi.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>

#include <cstring>
#include <exception>
#include <memory>

namespace quesail {
bool redisDriverAvailable();
std::unique_ptr<Database> connectRedis(const ConnectionProfile &profile);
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
    "redis",
    "valkey",
    "aliyun_tair",
    "dragonfly",
    "garnet",
    "falkordb",
    "kvrocks",
};

void *redisCreateDatabase(const void *profilePtr, char *errorBuf, size_t errorBufSize) {
    if (!profilePtr) {
        copyUtf8(QStringLiteral("Null ConnectionProfile pointer"), errorBuf, errorBufSize);
        return nullptr;
    }
    try {
        const auto *profile = static_cast<const quesail::ConnectionProfile *>(profilePtr);
        std::unique_ptr<quesail::Database> db = quesail::connectRedis(*profile);
        return db.release();
    } catch (const std::exception &e) {
        copyUtf8(QString::fromUtf8(e.what()), errorBuf, errorBufSize);
        return nullptr;
    } catch (...) {
        copyUtf8(QStringLiteral("Unknown error opening Redis connection"), errorBuf, errorBufSize);
        return nullptr;
    }
}

void redisDestroyDatabase(void *dbInstance) {
    delete static_cast<quesail::Database *>(dbInstance);
}

int redisInvokeHook(const char *hookName,
                    const void *,
                    char *outBuf,
                    size_t outBufSize,
                    char *errorBuf,
                    size_t errorBufSize) {
    if (!hookName)
        return 0;
    try {
        if (std::strcmp(hookName, "isAvailable") == 0) {
            const bool avail = quesail::redisDriverAvailable();
            copyUtf8(avail ? QStringLiteral("1") : QStringLiteral("0"), outBuf, outBufSize);
            return avail ? 1 : 0;
        }
    } catch (const std::exception &e) {
        copyUtf8(QString::fromUtf8(e.what()), errorBuf, errorBufSize);
        return 0;
    } catch (...) {
        copyUtf8(QStringLiteral("Unknown Redis plugin hook error"), errorBuf, errorBufSize);
        return 0;
    }
    return 0;
}

const QuesailDriverPluginDescriptor kDescriptor = {
    QUESAIL_DRIVER_PLUGIN_ABI_VERSION,
    uint32_t(sizeof(QuesailDriverPluginDescriptor)),
    "quesail.driver.redis",
    "Redis Family Native Driver (hiredis)",
    "1.0.0",
    kSupportedDrivers,
    sizeof(kSupportedDrivers) / sizeof(kSupportedDrivers[0]),
    &redisCreateDatabase,
    &redisDestroyDatabase,
    &redisInvokeHook,
};

} // namespace

QUESAIL_DRIVER_PLUGIN_EXPORT const QuesailDriverPluginDescriptor *quesail_driver_plugin_entry_v1() {
    return &kDescriptor;
}
