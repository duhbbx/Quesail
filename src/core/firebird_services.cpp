// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/firebird_services.hpp"

#include "../drivers/jdbc_bridge.hpp"
#include "quesail/driver_packages.hpp"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <stdexcept>

namespace quesail {
namespace {

FirebirdJdbcServiceRequest makeReq(const ConnectionProfile &profile, int action) {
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
    req.database = profile.database.trimmed();
    req.user = profile.user.trimmed().isEmpty() ? QStringLiteral("SYSDBA") : profile.user.trimmed();
    req.password = profile.password;
    return req;
}

} // namespace

QString firebirdBackupToFile(const ConnectionProfile &profile,
                             const QString &outputFbkPath,
                             int backupOptions,
                             const Cancellation &cancel) {
    auto req = makeReq(profile, 1);
    req.arg1 = outputFbkPath.trimmed();
    req.flag1 = backupOptions;
    req.timeoutMs = 120000;
    return runFirebirdJdbcService(req, cancel);
}

QString firebirdRestoreFromFile(const ConnectionProfile &profile,
                                const QString &inputFbkPath,
                                const QString &targetDatabasePath,
                                bool replaceExisting,
                                int pageSize,
                                const Cancellation &cancel) {
    auto req = makeReq(profile, 2);
    req.arg1 = inputFbkPath.trimmed();
    req.arg2 = targetDatabasePath.trimmed();
    req.flag1 = replaceExisting ? 1 : 0;
    req.flag2 = pageSize;
    req.timeoutMs = 120000;
    return runFirebirdJdbcService(req, cancel);
}

QString firebirdSweepDatabase(const ConnectionProfile &profile,
                              const Cancellation &cancel) {
    auto req = makeReq(profile, 3);
    req.timeoutMs = 120000;
    return runFirebirdJdbcService(req, cancel);
}

QString firebirdValidateDatabase(const ConnectionProfile &profile,
                                 bool checkOnly,
                                 const Cancellation &cancel) {
    auto req = makeReq(profile, 4);
    req.flag1 = checkOnly ? 1 : 0;
    req.timeoutMs = 120000;
    return runFirebirdJdbcService(req, cancel);
}

QString firebirdDatabaseStatistics(const ConnectionProfile &profile,
                                   int options,
                                   const Cancellation &cancel) {
    auto req = makeReq(profile, 5);
    req.flag1 = options;
    req.timeoutMs = 60000;
    return runFirebirdJdbcService(req, cancel);
}

QString firebirdCreateDatabase(const ConnectionProfile &profile,
                               const QString &targetDatabasePath,
                               const QString &defaultCharset,
                               int pageSize,
                               const Cancellation &cancel) {
    auto req = makeReq(profile, 6);
    req.database = targetDatabasePath.trimmed();
    req.arg2 = defaultCharset.trimmed().isEmpty() ? QStringLiteral("UTF8") : defaultCharset.trimmed();
    req.flag1 = pageSize > 0 ? pageSize : 8192;
    req.timeoutMs = 30000;
    return runFirebirdJdbcService(req, cancel);
}

QString firebirdSetDatabaseMode(const ConnectionProfile &profile,
                                FirebirdMaintenanceMode mode,
                                bool value,
                                const Cancellation &cancel) {
    auto req = makeReq(profile, 7);
    req.flag1 = static_cast<int>(mode);
    req.flag2 = value ? 1 : 0;
    req.timeoutMs = 30000;
    return runFirebirdJdbcService(req, cancel);
}

QVector<FirebirdEventRecord> firebirdListenEvents(const ConnectionProfile &profile,
                                                  const QStringList &eventNames,
                                                  int maxEvents,
                                                  int timeoutMs,
                                                  const Cancellation &cancel) {
    auto req = makeReq(profile, 8);
    req.arg1 = eventNames.join(QLatin1Char(','));
    req.flag1 = maxEvents;
    req.timeoutMs = qBound(200, timeoutMs, 15000);
    const QString json = runFirebirdJdbcService(req, cancel);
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
    auto req = makeReq(profile, 9);
    req.arg1 = configOverride;
    req.timeoutMs = qBound(500, timeoutMs, 15000);
    return runFirebirdJdbcService(req, cancel);
}

} // namespace quesail
