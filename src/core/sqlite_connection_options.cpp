// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlite_connection_options.hpp"

#include "quesail/database_export_tools.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QStringList>

namespace quesail {
namespace {

constexpr int kMaxSqliteAttachments = 16;
constexpr int kMaxSqliteExtensions = 16;

bool isAllowedJournalMode(const QString &mode) {
    static const QStringList kModes = {
        QStringLiteral("DELETE"), QStringLiteral("TRUNCATE"),
        QStringLiteral("PERSIST"), QStringLiteral("MEMORY"),
        QStringLiteral("WAL"), QStringLiteral("OFF")
    };
    return kModes.contains(mode.trimmed().toUpper());
}

} // namespace

QJsonObject sqliteConnectionOptionsToJson(const SqliteConnectionOptions &opt) {
    QJsonArray extArr;
    for (int i = 0; i < int(opt.extensionPaths.size()) && i < kMaxSqliteExtensions; ++i) {
        const QString trimmed = opt.extensionPaths.at(i).trimmed();
        if (!trimmed.isEmpty())
            extArr.append(trimmed);
    }
    QJsonArray attachArr;
    for (int i = 0; i < int(opt.attachedDatabases.size()) && i < kMaxSqliteAttachments; ++i) {
        const auto &pair = opt.attachedDatabases.at(i);
        if (!pair.first.trimmed().isEmpty() && !pair.second.trimmed().isEmpty()) {
            attachArr.append(QJsonObject{
                {QStringLiteral("alias"), pair.first.trimmed()},
                {QStringLiteral("path"), pair.second.trimmed()}
            });
        }
    }
    // Note: SQLCipher passphrase is NEVER persisted in SqliteConnectionOptions JSON.
    return QJsonObject{
        {QStringLiteral("busyTimeoutMs"), opt.busyTimeoutMs},
        {QStringLiteral("foreignKeys"), opt.foreignKeys},
        {QStringLiteral("immutable"), opt.immutable},
        {QStringLiteral("inMemory"), opt.inMemory},
        {QStringLiteral("journalMode"), opt.journalMode.trimmed().toUpper()},
        {QStringLiteral("extensionPaths"), extArr},
        {QStringLiteral("attachedDatabases"), attachArr},
        {QStringLiteral("sqlCipherEnabled"), opt.sqlCipherEnabled},
        {QStringLiteral("sqlCipherCompatibility"), opt.sqlCipherCompatibility},
        {QStringLiteral("sqlCipherKdfIter"), opt.sqlCipherKdfIter},
        {QStringLiteral("sqlCipherPageSize"), opt.sqlCipherPageSize},
        {QStringLiteral("sqlCipherLibraryPath"), opt.sqlCipherLibraryPath.trimmed()}
    };
}

void readSqliteConnectionOptions(SqliteConnectionOptions &opt, const QJsonObject &obj) {
    opt = SqliteConnectionOptions{};
    if (obj.isEmpty())
        return;
    const int timeout = obj.value(QStringLiteral("busyTimeoutMs")).toInt(5000);
    opt.busyTimeoutMs = timeout <= 0 ? 5000 : qBound(100, timeout, 600000);
    opt.foreignKeys = obj.value(QStringLiteral("foreignKeys")).toBool(true);
    opt.immutable = obj.value(QStringLiteral("immutable")).toBool(false);
    opt.inMemory = obj.value(QStringLiteral("inMemory")).toBool(false);
    const QString jm = obj.value(QStringLiteral("journalMode")).toString().trimmed().toUpper();
    if (isAllowedJournalMode(jm))
        opt.journalMode = jm;
    const QJsonArray extArr = obj.value(QStringLiteral("extensionPaths")).toArray();
    for (int i = 0; i < int(extArr.size()) && int(opt.extensionPaths.size()) < kMaxSqliteExtensions; ++i) {
        const QString p = extArr.at(i).toString().trimmed();
        if (!p.isEmpty())
            opt.extensionPaths.push_back(p);
    }
    const QJsonArray attachArr = obj.value(QStringLiteral("attachedDatabases")).toArray();
    for (int i = 0; i < int(attachArr.size()) && int(opt.attachedDatabases.size()) < kMaxSqliteAttachments; ++i) {
        const QJsonObject item = attachArr.at(i).toObject();
        const QString alias = item.value(QStringLiteral("alias")).toString().trimmed();
        const QString path = item.value(QStringLiteral("path")).toString().trimmed();
        if (!alias.isEmpty() && !path.isEmpty())
            opt.attachedDatabases.push_back(qMakePair(alias, path));
    }
    opt.sqlCipherEnabled = obj.value(QStringLiteral("sqlCipherEnabled")).toBool(false);
    opt.sqlCipherCompatibility = qBound(1, obj.value(QStringLiteral("sqlCipherCompatibility")).toInt(4), 4);
    const int iter = obj.value(QStringLiteral("sqlCipherKdfIter")).toInt(0);
    opt.sqlCipherKdfIter = iter <= 0 ? 0 : qBound(1000, iter, 2000000);
    const int ps = obj.value(QStringLiteral("sqlCipherPageSize")).toInt(0);
    opt.sqlCipherPageSize = (ps >= 512 && ps <= 65536 && (ps & (ps - 1)) == 0) ? ps : 0;
    opt.sqlCipherLibraryPath = obj.value(QStringLiteral("sqlCipherLibraryPath")).toString().trimmed();
}

QString validateSqliteConnectionOptions(const ConnectionProfile &profile) {
    if (profile.driver != DatabaseKind::SQLite)
        return {};
    const auto &opt = profile.sqlite;
    if (opt.busyTimeoutMs < 0 || opt.busyTimeoutMs > 600000)
        return quesail::trText(QStringLiteral("SQLite 锁等待超时须在 0 至 600000 毫秒之间"));
    if (!opt.journalMode.trimmed().isEmpty() && !isAllowedJournalMode(opt.journalMode))
        return quesail::trText(QStringLiteral("不支持的 SQLite 日志模式：%1")).arg(opt.journalMode);
    if (opt.extensionPaths.size() > kMaxSqliteExtensions)
        return quesail::trText(QStringLiteral("SQLite 动态扩展最多支持 %1 个")).arg(kMaxSqliteExtensions);
    for (int i = 0; i < int(opt.extensionPaths.size()); ++i) {
        const auto spec = validateSqliteExtensionSpec(opt.extensionPaths.at(i), QString());
        if (!spec.valid)
            return spec.error;
    }
    if (opt.attachedDatabases.size() > kMaxSqliteAttachments)
        return quesail::trText(QStringLiteral("SQLite 附加数据库最多支持 %1 个")).arg(kMaxSqliteAttachments);
    QSet<QString> seenAliases;
    for (int i = 0; i < int(opt.attachedDatabases.size()); ++i) {
        const auto &pair = opt.attachedDatabases.at(i);
        const QString lowerAlias = pair.first.trimmed().toLower();
        if (seenAliases.contains(lowerAlias))
            return quesail::trText(QStringLiteral("SQLite 附加数据库别名重复：%1")).arg(pair.first);
        seenAliases.insert(lowerAlias);
        QString err;
        (void)buildSqliteAttachDatabaseSql(pair.second, pair.first, &err);
        if (!err.isEmpty())
            return err;
    }
    if (opt.sqlCipherEnabled) {
        if (opt.sqlCipherCompatibility < 1 || opt.sqlCipherCompatibility > 4)
            return quesail::trText(QStringLiteral("SQLCipher 兼容版本须在 1 至 4 之间"));
        if (opt.sqlCipherKdfIter != 0 && (opt.sqlCipherKdfIter < 1000 || opt.sqlCipherKdfIter > 2000000))
            return quesail::trText(QStringLiteral("SQLCipher KDF 迭代次数须为 0（默认）或 1000 至 2000000"));
        if (opt.sqlCipherPageSize != 0 &&
            (opt.sqlCipherPageSize < 512 || opt.sqlCipherPageSize > 65536 ||
             (opt.sqlCipherPageSize & (opt.sqlCipherPageSize - 1)) != 0)) {
            return quesail::trText(QStringLiteral("SQLCipher 页大小须为 0（默认）或 512 至 65536 的 2 的幂"));
        }
        if (opt.sqlCipherLibraryPath.contains(QChar::Null))
            return quesail::trText(QStringLiteral("SQLCipher 动态库路径包含无效字符"));
    }
    return {};
}

bool sqliteAllowsWalReadConcurrency(const ConnectionProfile &profile) {
    if (profile.driver != DatabaseKind::SQLite || profile.sqlite.inMemory ||
        profile.database.trimmed() == QLatin1String(":memory:") ||
        profile.ssh.enabled || profile.http.enabled) {
        return false;
    }
    return profile.readOnly ||
           profile.sqlite.immutable ||
           profile.sqlite.journalMode.compare(QLatin1String("WAL"), Qt::CaseInsensitive) == 0;
}

} // namespace quesail
