// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlite_runtime.hpp"

#include "quesail/connection_options.hpp"
#include "quesail/database_export_tools.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"

#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <QUrl>
#include <sqlite3.h>
#include <stdexcept>
#if defined(Q_OS_MACOS) && !defined(SQLITE_OMIT_LOAD_EXTENSION)
#include <dlfcn.h>
#endif

namespace quesail {
namespace {

[[noreturn]] void failRuntime(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

bool isValidJournalMode(const QString &mode) {
    static const QStringList kAllowed = {
        QStringLiteral("DELETE"), QStringLiteral("TRUNCATE"),
        QStringLiteral("PERSIST"), QStringLiteral("MEMORY"),
        QStringLiteral("WAL"), QStringLiteral("OFF")
    };
    return kAllowed.contains(mode.trimmed().toUpper());
}

} // namespace

QString resolveSqliteOpenTarget(const ConnectionProfile &profile, int *outFlags) {
    const QString trimmed = profile.database.trimmed();
    if (profile.sqlite.inMemory || trimmed == QLatin1String(":memory:")) {
        if (outFlags)
            *outFlags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX;
        return QStringLiteral(":memory:");
    }
    const QString normalized = normalizeSqliteDatabasePath(trimmed);
    if (profile.sqlite.immutable) {
        if (outFlags)
            *outFlags = SQLITE_OPEN_READONLY | SQLITE_OPEN_URI | SQLITE_OPEN_NOMUTEX;
        const QString absPath = QFileInfo(normalized).absoluteFilePath();
        const QByteArray encoded = QUrl::fromLocalFile(absPath).toEncoded();
        return QString::fromUtf8(encoded) + QStringLiteral("?mode=ro&immutable=1");
    }
    int flags = (profile.readOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE) | SQLITE_OPEN_NOMUTEX;
    if (normalized.startsWith(QLatin1String("file:"), Qt::CaseInsensitive))
        flags |= SQLITE_OPEN_URI;
    if (outFlags)
        *outFlags = flags;
    return normalized;
}

void checkUnencryptedHeaderOrThrow(const ConnectionProfile &profile) {
    if (profile.sqlite.sqlCipherEnabled || profile.sqlite.inMemory)
        return;
    const QString trimmed = profile.database.trimmed();
    if (trimmed.isEmpty() || trimmed == QLatin1String(":memory:") ||
        trimmed.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        return;
    }
    const QString normalized = normalizeSqliteDatabasePath(trimmed);
    QFile file(normalized);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return;
    const qint64 size = file.size();
    const QByteArray header = file.read(64);
    if (looksLikeEncryptedSqliteHeader(header, size)) {
        failRuntime(quesail::trText(
            QStringLiteral("检测到该文件可能是 SQLCipher 加密的 SQLite 数据库。请在连接高级设置中勾选「启用 SQLCipher 加密」并输入密钥后重试。")));
    }
}

void configureSqliteConnectionSession(sqlite3 *db, const ConnectionProfile &profile) {
    if (!db)
        return;
    const int timeoutMs = profile.sqlite.busyTimeoutMs > 0
                              ? qBound(100, profile.sqlite.busyTimeoutMs, 600000)
                              : 5000;
    sqlite3_busy_timeout(db, timeoutMs);

    const char *fkSql = profile.sqlite.foreignKeys ? "PRAGMA foreign_keys=ON" : "PRAGMA foreign_keys=OFF";
    sqlite3_exec(db, fkSql, nullptr, nullptr, nullptr);

    const QString jm = profile.sqlite.journalMode.trimmed().toUpper();
    if (!jm.isEmpty() && !profile.readOnly && !profile.sqlite.immutable && isValidJournalMode(jm)) {
        const QByteArray jmSql = QStringLiteral("PRAGMA journal_mode=%1").arg(jm).toUtf8();
        char *errMsg = nullptr;
        const int rc = sqlite3_exec(db, jmSql.constData(), nullptr, nullptr, &errMsg);
        if (rc != SQLITE_OK) {
            const QString err = errMsg ? QString::fromUtf8(errMsg) : QString::fromUtf8(sqlite3_errmsg(db));
            if (errMsg) sqlite3_free(errMsg);
            failRuntime(quesail::trText(QStringLiteral("设置 SQLite journal_mode 失败：%1")).arg(err));
        }
    }

    for (int i = 0; i < int(profile.sqlite.extensionPaths.size()); ++i) {
        const QString rawPath = profile.sqlite.extensionPaths.at(i).trimmed();
        if (rawPath.isEmpty())
            continue;
        const auto spec = validateSqliteExtensionSpec(rawPath, QString());
        if (!spec.valid)
            failRuntime(spec.error);
#if defined(SQLITE_OMIT_LOAD_EXTENSION)
        failRuntime(quesail::trText(
            QStringLiteral("当前构建启用了 SQLITE_OMIT_LOAD_EXTENSION，不支持动态加载扩展：%1"))
                        .arg(spec.normalizedPath));
#elif defined(Q_OS_MACOS)
        using FnEnable = int (*)(sqlite3 *, int);
        using FnLoad = int (*)(sqlite3 *, const char *, const char *, char **);
        auto fnEnable = reinterpret_cast<FnEnable>(dlsym(RTLD_DEFAULT, "sqlite3_enable_load_extension"));
        auto fnLoad = reinterpret_cast<FnLoad>(dlsym(RTLD_DEFAULT, "sqlite3_load_extension"));
        if (!fnEnable || !fnLoad) {
            failRuntime(quesail::trText(
                QStringLiteral("当前系统 libsqlite3 未导出动态扩展加载接口（可使用 SQLCipher 或自编译 SQLite）：%1"))
                            .arg(spec.normalizedPath));
        }
        if (fnEnable(db, 1) != SQLITE_OK) {
            failRuntime(quesail::trText(QStringLiteral("无法启用 SQLite 动态扩展加载：%1"))
                            .arg(QString::fromUtf8(sqlite3_errmsg(db))));
        }
        char *errMsg = nullptr;
        const QByteArray pathBytes = QFile::encodeName(spec.normalizedPath);
        const int rc = fnLoad(db, pathBytes.constData(), nullptr, &errMsg);
        fnEnable(db, 0);
        if (rc != SQLITE_OK) {
            const QString err = errMsg ? QString::fromUtf8(errMsg) : QString::fromUtf8(sqlite3_errmsg(db));
            if (errMsg) sqlite3_free(errMsg);
            failRuntime(quesail::trText(QStringLiteral("加载 SQLite 扩展失败（%1）：%2"))
                            .arg(spec.normalizedPath, err));
        }
#else
        if (sqlite3_enable_load_extension(db, 1) != SQLITE_OK) {
            failRuntime(quesail::trText(QStringLiteral("无法启用 SQLite 动态扩展加载：%1"))
                            .arg(QString::fromUtf8(sqlite3_errmsg(db))));
        }
        char *errMsg = nullptr;
        const QByteArray pathBytes = QFile::encodeName(spec.normalizedPath);
        const int rc = sqlite3_load_extension(db, pathBytes.constData(), nullptr, &errMsg);
        sqlite3_enable_load_extension(db, 0);
        if (rc != SQLITE_OK) {
            const QString err = errMsg ? QString::fromUtf8(errMsg) : QString::fromUtf8(sqlite3_errmsg(db));
            if (errMsg) sqlite3_free(errMsg);
            failRuntime(quesail::trText(QStringLiteral("加载 SQLite 扩展失败（%1）：%2"))
                            .arg(spec.normalizedPath, err));
        }
#endif
    }

    for (int i = 0; i < int(profile.sqlite.attachedDatabases.size()); ++i) {
        const auto &pair = profile.sqlite.attachedDatabases.at(i);
        if (pair.first.trimmed().isEmpty() || pair.second.trimmed().isEmpty())
            continue;
        QString err;
        const QString attachSql = buildSqliteAttachDatabaseSql(pair.second, pair.first, &err);
        if (!err.isEmpty())
            failRuntime(err);
        const QByteArray sqlBytes = attachSql.toUtf8();
        char *errMsg = nullptr;
        const int rc = sqlite3_exec(db, sqlBytes.constData(), nullptr, nullptr, &errMsg);
        if (rc != SQLITE_OK) {
            const QString msg = errMsg ? QString::fromUtf8(errMsg) : QString::fromUtf8(sqlite3_errmsg(db));
            if (errMsg) sqlite3_free(errMsg);
            failRuntime(quesail::trText(QStringLiteral("附加 SQLite 数据库 %1 失败：%2"))
                            .arg(pair.first, msg));
        }
    }
}

} // namespace quesail
