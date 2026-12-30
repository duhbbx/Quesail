// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/firebird_services.hpp"

#ifdef QUESAIL_HAS_JDBC
#include "../drivers/jdbc_bridge.hpp"
#endif
#include "quesail/driver_packages.hpp"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <stdexcept>

namespace quesail {
namespace {

QString callFirebirdService(const ConnectionProfile &profile,
                            int action,
                            const QString &arg1,
                            const QString &arg2,
                            int flag1,
                            int flag2,
                            int timeoutMs,
                            const Cancellation &cancel,
                            const QString &databaseOverride = {}) {
#ifdef QUESAIL_HAS_JDBC
    if (profile.driver != DatabaseKind::Firebird)
        throw std::invalid_argument("此操作仅支持 Firebird 连接。");
    const QString jar = jdbcJarPath(DatabaseKind::Firebird, profile.jdbcDriverJar);
    if (jar.isEmpty() || !QFileInfo(jar).isFile())
        throw std::runtime_error("未找到 Firebird JDBC 驱动（jaybird）。请在「工具 → 驱动与运行时」下载安装。");
    FirebirdJdbcServiceRequest req;
    req.driverJar = QFileInfo(jar).absoluteFilePath();
    req.action = action;
    req.host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    req.port = profile.port > 0 ? profile.port : 3050;
    req.database = databaseOverride.isEmpty() ? profile.database.trimmed() : databaseOverride.trimmed();
    req.user = profile.user.trimmed().isEmpty() ? QStringLiteral("SYSDBA") : profile.user.trimmed();
    req.password = profile.password;
    req.arg1 = arg1;
    req.arg2 = arg2;
    req.flag1 = flag1;
    req.flag2 = flag2;
    req.timeoutMs = timeoutMs;
    return runFirebirdJdbcService(req, cancel);
#else
    (void)profile;
    (void)action;
    (void)arg1;
    (void)arg2;
    (void)flag1;
    (void)flag2;
    (void)timeoutMs;
    (void)cancel;
    (void)databaseOverride;
    throw std::runtime_error("当前构建未启用 JDBC 支持。");
#endif
}

} // namespace

QString firebirdBackupToFile(const ConnectionProfile &profile,
                             const QString &outputFbkPath,
                             int backupOptions,
                             const Cancellation &cancel) {
    return callFirebirdService(profile, 1, outputFbkPath.trimmed(), {}, backupOptions, 0, 120000, cancel);
}

QString firebirdRestoreFromFile(const ConnectionProfile &profile,
                                const QString &inputFbkPath,
                                const QString &targetDatabasePath,
                                bool replaceExisting,
                                int pageSize,
                                const Cancellation &cancel) {
    return callFirebirdService(profile, 2, inputFbkPath.trimmed(), targetDatabasePath.trimmed(),
                               replaceExisting ? 1 : 0, pageSize, 120000, cancel);
}

QString firebirdSweepDatabase(const ConnectionProfile &profile,
                              const Cancellation &cancel) {
    return callFirebirdService(profile, 3, {}, {}, 0, 0, 120000, cancel);
}

QString firebirdValidateDatabase(const ConnectionProfile &profile,
                                 bool checkOnly,
                                 const Cancellation &cancel) {
    return callFirebirdService(profile, 4, {}, {}, checkOnly ? 1 : 0, 0, 120000, cancel);
}

QString firebirdDatabaseStatistics(const ConnectionProfile &profile,
                                   int options,
                                   const Cancellation &cancel) {
    return callFirebirdService(profile, 5, {}, {}, options, 0, 60000, cancel);
}

QString firebirdCreateDatabase(const ConnectionProfile &profile,
                               const QString &targetDatabasePath,
                               const QString &defaultCharset,
                               int pageSize,
                               const Cancellation &cancel) {
    const QString charset = defaultCharset.trimmed().isEmpty() ? QStringLiteral("UTF8") : defaultCharset.trimmed();
    return callFirebirdService(profile, 6, {}, charset, pageSize > 0 ? pageSize : 8192, 0, 30000, cancel,
                               targetDatabasePath.trimmed());
}

QString firebirdSetDatabaseMode(const ConnectionProfile &profile,
                                FirebirdMaintenanceMode mode,
                                bool value,
                                const Cancellation &cancel) {
    return callFirebirdService(profile, 7, {}, {}, static_cast<int>(mode), value ? 1 : 0, 30000, cancel);
}

QVector<FirebirdEventRecord> firebirdListenEvents(const ConnectionProfile &profile,
                                                  const QStringList &eventNames,
                                                  int maxEvents,
                                                  int timeoutMs,
                                                  const Cancellation &cancel) {
    const QString json = callFirebirdService(profile, 8, eventNames.join(QLatin1Char(',')), {},
                                             maxEvents, 0, qBound(200, timeoutMs, 15000), cancel);
    QVector<FirebirdEventRecord> out;
    const auto doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isArray())
        return out;
    const auto arr = doc.array();
    out.reserve(arr.size());
    for (const auto &item : arr) {
        if (!item.isObject())
            continue;
        const auto obj = item.toObject();
        FirebirdEventRecord rec;
        rec.name = obj.value(QStringLiteral("name")).toString();
        rec.count = obj.value(QStringLiteral("count")).toInt();
        rec.timeMs = static_cast<qint64>(obj.value(QStringLiteral("timeMs")).toDouble());
        out.push_back(std::move(rec));
    }
    return out;
}

QString firebirdCaptureTrace(const ConnectionProfile &profile,
                             const QString &configOverride,
                             int timeoutMs,
                             const Cancellation &cancel) {
    return callFirebirdService(profile, 9, configOverride, {}, 0, 0, qBound(500, timeoutMs, 15000), cancel);
}

} // namespace quesail
