// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlcipher_driver.hpp"

#include "quesail/connection_options.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "sqlite_runtime.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QMetaType>
#include <QScopeGuard>
#include <QStringList>
#include <algorithm>
#include <atomic>
#include <memory>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kRcOk = 0;
constexpr int kRcRow = 100;
constexpr int kRcDone = 101;
constexpr int kTypeInt = 1;
constexpr int kTypeFloat = 2;
constexpr int kTypeBlob = 4;
constexpr int kTypeNull = 5;

struct CipherHandle;
struct CipherStmt;

using FnOpenV2 = int (*)(const char *, CipherHandle **, int, const char *);
using FnClose = int (*)(CipherHandle *);
using FnExec = int (*)(CipherHandle *, const char *, int (*)(void *, int, char **, char **), void *, char **);
using FnFree = void (*)(void *);
using FnErrMsg = const char *(*)(CipherHandle *);
using FnBusyTimeout = int (*)(CipherHandle *, int);
using FnPrepareV2 = int (*)(CipherHandle *, const char *, int, CipherStmt **, const char **);
using FnFinalize = int (*)(CipherStmt *);
using FnStep = int (*)(CipherStmt *);
using FnBindNull = int (*)(CipherStmt *, int);
using FnBindInt64 = int (*)(CipherStmt *, int, qint64);
using FnBindDouble = int (*)(CipherStmt *, int, double);
using FnBindText = int (*)(CipherStmt *, int, const char *, int, void (*)(void *));
using FnBindBlob = int (*)(CipherStmt *, int, const void *, int, void (*)(void *));
using FnBindParamCount = int (*)(CipherStmt *);
using FnColumnCount = int (*)(CipherStmt *);
using FnColumnName = const char *(*)(CipherStmt *, int);
using FnColumnDeclType = const char *(*)(CipherStmt *, int);
using FnColumnType = int (*)(CipherStmt *, int);
using FnColumnInt64 = qint64 (*)(CipherStmt *, int);
using FnColumnDouble = double (*)(CipherStmt *, int);
using FnColumnText = const unsigned char *(*)(CipherStmt *, int);
using FnColumnBlob = const void *(*)(CipherStmt *, int);
using FnColumnBytes = int (*)(CipherStmt *, int);
using FnChanges = int (*)(CipherHandle *);
using FnGetAutocommit = int (*)(CipherHandle *);
using FnLibVersion = const char *(*)();
using FnProgressHandler = void (*)(CipherHandle *, int, int (*)(void *), void *);
using FnKey = int (*)(CipherHandle *, const void *, int);

#define QUESAIL_CIPHER_TRANSIENT (reinterpret_cast<void (*)(void *)>(-1))

struct CipherApi {
    std::shared_ptr<QLibrary> lib;
    FnOpenV2 open_v2 = nullptr;
    FnClose close = nullptr;
    FnExec exec = nullptr;
    FnFree free_mem = nullptr;
    FnErrMsg errmsg = nullptr;
    FnBusyTimeout busy_timeout = nullptr;
    FnPrepareV2 prepare_v2 = nullptr;
    FnFinalize finalize = nullptr;
    FnStep step = nullptr;
    FnBindNull bind_null = nullptr;
    FnBindInt64 bind_int64 = nullptr;
    FnBindDouble bind_double = nullptr;
    FnBindText bind_text = nullptr;
    FnBindBlob bind_blob = nullptr;
    FnBindParamCount bind_parameter_count = nullptr;
    FnColumnCount column_count = nullptr;
    FnColumnName column_name = nullptr;
    FnColumnDeclType column_decltype = nullptr;
    FnColumnType column_type = nullptr;
    FnColumnInt64 column_int64 = nullptr;
    FnColumnDouble column_double = nullptr;
    FnColumnText column_text = nullptr;
    FnColumnBlob column_blob = nullptr;
    FnColumnBytes column_bytes = nullptr;
    FnChanges changes = nullptr;
    FnGetAutocommit get_autocommit = nullptr;
    FnLibVersion libversion = nullptr;
    FnProgressHandler progress_handler = nullptr;
    FnKey key = nullptr;

    template <typename T>
    bool resolve(T &fn, const char *name) {
        fn = reinterpret_cast<T>(lib->resolve(name));
        return fn != nullptr;
    }
};

[[noreturn]] void failCipher(const QString &msg) {
    throw std::runtime_error(msg.toStdString());
}

QString escapeSqlString(QString s) {
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return s;
}

CipherApi loadCipherApi(const QString &customPath) {
    const QString path = probeSqlCipherLibraryPath(customPath);
    if (path.isEmpty()) {
        failCipher(quesail::trText(
            QStringLiteral("未找到 SQLCipher 动态库（libsqlcipher）。请安装 SQLCipher（例如 macOS: brew install sqlcipher）或在 SQLite 连接高级设置中指定动态库路径。")));
    }
    CipherApi api;
    api.lib = std::make_shared<QLibrary>(path);
    if (!api.lib->load()) {
        failCipher(quesail::trText(QStringLiteral("无法加载 SQLCipher 动态库（%1）：%2"))
                       .arg(path, api.lib->errorString()));
    }
    const bool ok =
        api.resolve(api.open_v2, "sqlite3_open_v2") &&
        api.resolve(api.close, "sqlite3_close") &&
        api.resolve(api.exec, "sqlite3_exec") &&
        api.resolve(api.free_mem, "sqlite3_free") &&
        api.resolve(api.errmsg, "sqlite3_errmsg") &&
        api.resolve(api.busy_timeout, "sqlite3_busy_timeout") &&
        api.resolve(api.prepare_v2, "sqlite3_prepare_v2") &&
        api.resolve(api.finalize, "sqlite3_finalize") &&
        api.resolve(api.step, "sqlite3_step") &&
        api.resolve(api.bind_null, "sqlite3_bind_null") &&
        api.resolve(api.bind_int64, "sqlite3_bind_int64") &&
        api.resolve(api.bind_double, "sqlite3_bind_double") &&
        api.resolve(api.bind_text, "sqlite3_bind_text") &&
        api.resolve(api.bind_blob, "sqlite3_bind_blob") &&
        api.resolve(api.bind_parameter_count, "sqlite3_bind_parameter_count") &&
        api.resolve(api.column_count, "sqlite3_column_count") &&
        api.resolve(api.column_name, "sqlite3_column_name") &&
        api.resolve(api.column_decltype, "sqlite3_column_decltype") &&
        api.resolve(api.column_type, "sqlite3_column_type") &&
        api.resolve(api.column_int64, "sqlite3_column_int64") &&
        api.resolve(api.column_double, "sqlite3_column_double") &&
        api.resolve(api.column_text, "sqlite3_column_text") &&
        api.resolve(api.column_blob, "sqlite3_column_blob") &&
        api.resolve(api.column_bytes, "sqlite3_column_bytes") &&
        api.resolve(api.changes, "sqlite3_changes") &&
        api.resolve(api.get_autocommit, "sqlite3_get_autocommit") &&
        api.resolve(api.libversion, "sqlite3_libversion") &&
        api.resolve(api.progress_handler, "sqlite3_progress_handler");
    api.resolve(api.key, "sqlite3_key");
    if (!ok) {
        failCipher(quesail::trText(QStringLiteral("SQLCipher 动态库缺少必需符号：%1")).arg(path));
    }
    return api;
}

class SqlCipherDatabase final : public Database {
    CipherApi api_;
    CipherHandle *db_ = nullptr;

    void execSimpleOrThrow(const QString &sql, const QString &contextLabel) {
        const QByteArray bytes = sql.toUtf8();
        char *errMsg = nullptr;
        const int rc = api_.exec(db_, bytes.constData(), nullptr, nullptr, &errMsg);
        if (rc != kRcOk) {
            const QString err = errMsg ? QString::fromUtf8(errMsg) : QString::fromUtf8(api_.errmsg(db_));
            if (errMsg && api_.free_mem) api_.free_mem(errMsg);
            failCipher(quesail::trText(QStringLiteral("%1：%2")).arg(contextLabel, err));
        }
    }

public:
    explicit SqlCipherDatabase(const ConnectionProfile &p) : api_(loadCipherApi(p.sqlite.sqlCipherLibraryPath)) {
        int flags = 0;
        const QString target = resolveSqliteOpenTarget(p, &flags);
        const QByteArray targetBytes = target.toUtf8();
        if (api_.open_v2(targetBytes.constData(), &db_, flags, nullptr) != kRcOk) {
            const QString err = db_ ? QString::fromUtf8(api_.errmsg(db_)) : QStringLiteral("open failed");
            if (db_) { api_.close(db_); db_ = nullptr; }
            failCipher(err);
        }

        const QByteArray keyBytes = p.password.toUtf8();
        if (api_.key) {
            if (api_.key(db_, keyBytes.constData(), int(keyBytes.size())) != kRcOk) {
                const QString err = QString::fromUtf8(api_.errmsg(db_));
                api_.close(db_);
                db_ = nullptr;
                failCipher(quesail::trText(QStringLiteral("SQLCipher 密钥设置失败：%1")).arg(err));
            }
        } else {
            const QString keyPragma = QStringLiteral("PRAGMA key = '%1'").arg(escapeSqlString(p.password));
            execSimpleOrThrow(keyPragma, quesail::trText(QStringLiteral("SQLCipher 密钥设置失败")));
        }

        SqlCipherSessionOptions sessOpt;
        sessOpt.cipherCompatibility = p.sqlite.sqlCipherCompatibility;
        sessOpt.kdfIter = p.sqlite.sqlCipherKdfIter;
        sessOpt.cipherPageSize = p.sqlite.sqlCipherPageSize;
        QString optErr;
        const QStringList pragmas = buildSqlCipherSessionPragmas(sessOpt, &optErr);
        if (!optErr.isEmpty()) {
            api_.close(db_);
            db_ = nullptr;
            failCipher(optErr);
        }
        for (int i = 0; i < int(pragmas.size()); ++i)
            execSimpleOrThrow(pragmas.at(i), quesail::trText(QStringLiteral("SQLCipher 会话参数设置失败")));

        // Verify decryption immediately so wrong passphrases fail cleanly before any query runs.
        char *errMsg = nullptr;
        if (api_.exec(db_, "SELECT count(*) FROM sqlite_master;", nullptr, nullptr, &errMsg) != kRcOk) {
            if (errMsg && api_.free_mem) api_.free_mem(errMsg);
            api_.close(db_);
            db_ = nullptr;
            failCipher(quesail::trText(
                QStringLiteral("无法解密 SQLCipher 数据库：密钥不正确或加密参数（兼容版本/KDF 迭代/页大小）不匹配。")));
        }

        const int timeoutMs = p.sqlite.busyTimeoutMs > 0
                                  ? qBound(100, p.sqlite.busyTimeoutMs, 600000)
                                  : 5000;
        api_.busy_timeout(db_, timeoutMs);
        api_.exec(db_, p.sqlite.foreignKeys ? "PRAGMA foreign_keys=ON" : "PRAGMA foreign_keys=OFF",
                  nullptr, nullptr, nullptr);

        const QString jm = p.sqlite.journalMode.trimmed().toUpper();
        static const QStringList kModes = {
            QStringLiteral("DELETE"), QStringLiteral("TRUNCATE"), QStringLiteral("PERSIST"),
            QStringLiteral("MEMORY"), QStringLiteral("WAL"), QStringLiteral("OFF")
        };
        if (!jm.isEmpty() && !p.readOnly && !p.sqlite.immutable && kModes.contains(jm))
            execSimpleOrThrow(QStringLiteral("PRAGMA journal_mode=%1").arg(jm),
                              quesail::trText(QStringLiteral("设置 SQLite journal_mode 失败")));

        for (int i = 0; i < int(p.sqlite.attachedDatabases.size()); ++i) {
            const auto &pair = p.sqlite.attachedDatabases.at(i);
            if (pair.first.trimmed().isEmpty() || pair.second.trimmed().isEmpty())
                continue;
            QString err;
            const QString attachSql = buildSqliteAttachDatabaseSql(pair.second, pair.first, &err);
            if (!err.isEmpty())
                failCipher(err);
            execSimpleOrThrow(attachSql, quesail::trText(QStringLiteral("附加 SQLite 数据库 %1 失败")).arg(pair.first));
        }
    }

    ~SqlCipherDatabase() override {
        if (db_) {
            api_.close(db_);
            db_ = nullptr;
        }
    }

    TransactionState transactionState() const override {
        return api_.get_autocommit(db_) ? TransactionState::Idle : TransactionState::Active;
    }

    QStringList tables() override {
        const auto result = execute(
            QStringLiteral("SELECT name FROM sqlite_schema WHERE type IN ('table','view') AND name NOT LIKE 'sqlite_%' ORDER BY name LIMIT 1000"),
            {1000, 2 * 1024 * 1024, 65536}, cancellation());
        QStringList out;
        for (int i = 0; i < int(result.rows.size()); ++i)
            out << result.rows.at(i).value(0).toString();
        return out;
    }

    QString serverVersion() override {
        return QStringLiteral("SQLCipher (%1)").arg(QString::fromUtf8(api_.libversion()));
    }

    QueryResult execute(const QString &query, QueryLimits limits, const Cancellation &cancel) override {
        return executeBound(query, {}, limits, cancel);
    }

    QueryResult executeBound(const QString &query,
                             const QVector<QVariant> &parameters,
                             QueryLimits limits,
                             const Cancellation &cancel) override {
        QueryResult result;
        const QByteArray bytes = query.toUtf8();
        CipherStmt *raw = nullptr;
        const char *tail = nullptr;
        if (api_.prepare_v2(db_, bytes.constData(), int(bytes.size()), &raw, &tail) != kRcOk)
            failCipher(QString::fromUtf8(api_.errmsg(db_)));
        if (!raw)
            failCipher(quesail::trText(QStringLiteral("SQL 没有可运行的内容")));
        auto cleanupStmt = [this](CipherStmt *s) { if (s) api_.finalize(s); };
        std::unique_ptr<CipherStmt, decltype(cleanupStmt)> stmt(raw, cleanupStmt);

        if (api_.bind_parameter_count(stmt.get()) != parameters.size())
            failCipher(quesail::trText(QStringLiteral("绑定参数数量不匹配")));
        for (int i = 0; i < int(parameters.size()); ++i) {
            const auto &v = parameters.at(i);
            int rc = kRcOk;
            if (!v.isValid() || v.isNull())
                rc = api_.bind_null(stmt.get(), i + 1);
            else if (v.userType() == QMetaType::QByteArray) {
                const QByteArray b = v.toByteArray();
                rc = api_.bind_blob(stmt.get(), i + 1, b.constData(), int(b.size()), QUESAIL_CIPHER_TRANSIENT);
            } else if (v.userType() == QMetaType::Double) {
                rc = api_.bind_double(stmt.get(), i + 1, v.toDouble());
            } else if (v.userType() == QMetaType::Int || v.userType() == QMetaType::LongLong || v.userType() == QMetaType::Bool) {
                rc = api_.bind_int64(stmt.get(), i + 1, v.toLongLong());
            } else {
                const QByteArray b = v.toString().toUtf8();
                rc = api_.bind_text(stmt.get(), i + 1, b.constData(), int(b.size()), QUESAIL_CIPHER_TRANSIENT);
            }
            if (rc != kRcOk)
                failCipher(QString::fromUtf8(api_.errmsg(db_)));
        }

        const int colCount = api_.column_count(stmt.get());
        for (int i = 0; i < colCount; ++i) {
            result.columns << QString::fromUtf8(api_.column_name(stmt.get(), i));
            const char *dt = api_.column_decltype(stmt.get(), i);
            result.columnTypes << (dt ? QString::fromUtf8(dt) : QString{});
        }

        if (cancel) {
            api_.progress_handler(db_, 1000, [](void *ptr) {
                return static_cast<std::atomic_bool *>(ptr)->load() ? 1 : 0;
            }, cancel.get());
        }
        struct ResetHandler {
            FnProgressHandler fn;
            CipherHandle *db;
            ~ResetHandler() { if (fn && db) fn(db, 0, nullptr, nullptr); }
        } reset{cancel ? api_.progress_handler : nullptr, db_};

        qint64 cachedBytes = 0;
        int rc = kRcDone;
        while ((!cancel || !cancel->load()) && (rc = api_.step(stmt.get())) == kRcRow) {
            if (result.rows.size() >= limits.maxRows || cachedBytes >= limits.maxBytes) {
                result.truncated = true;
                break;
            }
            QVector<QVariant> row;
            row.reserve(colCount);
            for (int col = 0; col < colCount; ++col) {
                switch (api_.column_type(stmt.get(), col)) {
                case kTypeNull:
                    row.push_back({});
                    break;
                case kTypeInt:
                    row.push_back(QVariant::fromValue<qlonglong>(api_.column_int64(stmt.get(), col)));
                    cachedBytes += 8;
                    break;
                case kTypeFloat:
                    row.push_back(api_.column_double(stmt.get(), col));
                    cachedBytes += 8;
                    break;
                case kTypeBlob: {
                    const int size = api_.column_bytes(stmt.get(), col);
                    const int take = std::min(size, limits.maxCellBytes);
                    row.push_back(QByteArray(static_cast<const char *>(api_.column_blob(stmt.get(), col)), take));
                    cachedBytes += take;
                    if (take < size) result.cellTruncated = true;
                    break;
                }
                default: {
                    const int size = api_.column_bytes(stmt.get(), col);
                    const int take = std::min(size, limits.maxCellBytes);
                    row.push_back(QString::fromUtf8(
                        reinterpret_cast<const char *>(api_.column_text(stmt.get(), col)), take));
                    cachedBytes += take;
                    if (take < size) result.cellTruncated = true;
                    break;
                }
                }
            }
            result.rows.push_back(std::move(row));
        }
        if (cancel && cancel->load())
            result.cancelled = true;
        else if (rc != kRcDone && rc != kRcRow && !result.truncated)
            result.error = QString::fromUtf8(api_.errmsg(db_));
        if (colCount == 0 && result.error.isEmpty() && !result.cancelled)
            result.affectedRows = api_.changes(db_);
        return result;
    }
};

} // namespace

QString findSqlCipherInDirectory(const QString &dirPath) {
    if (dirPath.trimmed().isEmpty())
        return {};
    const QDir dir(dirPath);
    if (!dir.exists())
        return {};
    const QStringList names = {
        sqlCipherPackageLibraryName(),
#if defined(Q_OS_MACOS)
        QStringLiteral("libsqlcipher.dylib"),
#elif defined(Q_OS_WIN)
        QStringLiteral("sqlcipher.dll"),
        QStringLiteral("libsqlcipher.dll"),
#else
        QStringLiteral("libsqlcipher.so"),
        QStringLiteral("libsqlcipher.so.0"),
#endif
    };
    const QStringList subDirs = {dirPath, dir.filePath(QStringLiteral("lib"))};
    for (int i = 0; i < int(subDirs.size()); ++i) {
        const QDir sub(subDirs.at(i));
        if (!sub.exists())
            continue;
        for (int j = 0; j < int(names.size()); ++j) {
            const QFileInfo fi(sub.filePath(names.at(j)));
            if (fi.isFile())
                return fi.absoluteFilePath();
        }
    }
    return {};
}

QString probeSqlCipherLibraryPath(const QString &customPath) {
    const QString trimmed = customPath.trimmed();
    if (!trimmed.isEmpty()) {
        const QFileInfo fi(trimmed);
        if (fi.isFile())
            return fi.absoluteFilePath();
        if (fi.isDir())
            return findSqlCipherInDirectory(trimmed);
        return {};
    }

    // Priority 1: Managed in-app downloaded directory.
    const QString managed = findSqlCipherInDirectory(driverPackageDirectory(DriverPackage::SqlCipher));
    if (!managed.isEmpty())
        return managed;

    // Priority 2: Bundled / app sibling directory.
    const QString bundledRoot = bundledDriverPackagesDirectory();
    const QString platform = packagePlatform();
    if (!bundledRoot.isEmpty() && !platform.isEmpty()) {
        const QString bundled = findSqlCipherInDirectory(
            QDir(bundledRoot).filePath(QStringLiteral("sqlcipher/%1/4.6.1").arg(platform)));
        if (!bundled.isEmpty())
            return bundled;
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        const QStringList appDirs = {
#if defined(Q_OS_MACOS)
            QDir(appDir).filePath(QStringLiteral("../Frameworks")),
#endif
            appDir,
            QDir(appDir).filePath(QStringLiteral("../lib")),
        };
        for (int i = 0; i < int(appDirs.size()); ++i) {
            const QString found = findSqlCipherInDirectory(appDirs.at(i));
            if (!found.isEmpty())
                return found;
        }
    }

    // Priority 3: System library locations.
    static const QStringList kCandidates = {
#if defined(Q_OS_MACOS)
        QStringLiteral("/opt/homebrew/opt/sqlcipher/lib/libsqlcipher.dylib"),
        QStringLiteral("/usr/local/opt/sqlcipher/lib/libsqlcipher.dylib"),
        QStringLiteral("libsqlcipher.dylib"),
        QStringLiteral("sqlcipher")
#elif defined(Q_OS_WIN)
        QStringLiteral("sqlcipher.dll"),
        QStringLiteral("libsqlcipher.dll"),
        QStringLiteral("sqlcipher")
#else
        QStringLiteral("/usr/lib/x86_64-linux-gnu/libsqlcipher.so.0"),
        QStringLiteral("/usr/lib/aarch64-linux-gnu/libsqlcipher.so.0"),
        QStringLiteral("/usr/lib64/libsqlcipher.so.0"),
        QStringLiteral("libsqlcipher.so.0"),
        QStringLiteral("libsqlcipher.so"),
        QStringLiteral("sqlcipher")
#endif
    };
    for (int i = 0; i < int(kCandidates.size()); ++i) {
        const QString cand = kCandidates.at(i);
        if (cand.startsWith(QLatin1Char('/'))) {
            if (QFileInfo::exists(cand))
                return cand;
            continue;
        }
        QLibrary probe(cand);
        if (probe.load()) {
            const QString loaded = probe.fileName();
            probe.unload();
            return loaded.isEmpty() ? cand : loaded;
        }
    }
    return {};
}

void createSqlCipherDatabaseFile(const QString &absPath,
                                 const QString &passphrase,
                                 int cipherCompatibility,
                                 int kdfIter,
                                 int cipherPageSize,
                                 bool walJournalMode,
                                 bool foreignKeys,
                                 const QString &customLibraryPath) {
    if (passphrase.isEmpty())
        failCipher(quesail::trText(QStringLiteral("请填写 SQLCipher 加密密钥。")));

    SqlCipherSessionOptions sessOpt;
    sessOpt.cipherCompatibility = cipherCompatibility;
    sessOpt.kdfIter = kdfIter;
    sessOpt.cipherPageSize = cipherPageSize;
    QString optErr;
    const QStringList pragmas = buildSqlCipherSessionPragmas(sessOpt, &optErr);
    if (!optErr.isEmpty())
        failCipher(optErr);

    const CipherApi api = loadCipherApi(customLibraryPath);
    CipherHandle *db = nullptr;
    const QByteArray encodedPath = QFile::encodeName(absPath);
    constexpr int kOpenReadWrite = 0x00000002;
    constexpr int kOpenCreate = 0x00000004;
    const int openRc = api.open_v2(encodedPath.constData(), &db, kOpenReadWrite | kOpenCreate, nullptr);
    const auto closeGuard = qScopeGuard([&] {
        if (db) {
            api.close(db);
            db = nullptr;
        }
    });
    if (openRc != kRcOk || !db) {
        const QString err = db ? QString::fromUtf8(api.errmsg(db))
                               : quesail::trText(QStringLiteral("无法创建 SQLCipher 数据库文件。"));
        failCipher(err);
    }

    auto execOrThrow = [&](const QString &sql, const QString &contextLabel) {
        const QByteArray bytes = sql.toUtf8();
        char *errMsg = nullptr;
        const int rc = api.exec(db, bytes.constData(), nullptr, nullptr, &errMsg);
        if (rc != kRcOk) {
            const QString err = errMsg ? QString::fromUtf8(errMsg) : QString::fromUtf8(api.errmsg(db));
            if (errMsg && api.free_mem)
                api.free_mem(errMsg);
            failCipher(quesail::trText(QStringLiteral("%1：%2")).arg(contextLabel, err));
        }
    };

    const QByteArray keyBytes = passphrase.toUtf8();
    if (api.key) {
        if (api.key(db, keyBytes.constData(), int(keyBytes.size())) != kRcOk) {
            failCipher(quesail::trText(QStringLiteral("SQLCipher 密钥设置失败：%1"))
                           .arg(QString::fromUtf8(api.errmsg(db))));
        }
    } else {
        execOrThrow(QStringLiteral("PRAGMA key = '%1';").arg(escapeSqlString(passphrase)),
                    quesail::trText(QStringLiteral("SQLCipher 密钥设置失败")));
    }

    for (int i = 0; i < int(pragmas.size()); ++i) {
        const QString p = pragmas.at(i);
        if (p.startsWith(QStringLiteral("SELECT "), Qt::CaseInsensitive))
            continue;
        execOrThrow(p, quesail::trText(QStringLiteral("SQLCipher 加密参数设置失败")));
    }

    execOrThrow(walJournalMode ? QStringLiteral("PRAGMA journal_mode = WAL;")
                               : QStringLiteral("PRAGMA journal_mode = DELETE;"),
                quesail::trText(QStringLiteral("设置 SQLCipher journal_mode 失败")));
    execOrThrow(foreignKeys ? QStringLiteral("PRAGMA foreign_keys = ON;")
                            : QStringLiteral("PRAGMA foreign_keys = OFF;"),
                quesail::trText(QStringLiteral("设置 SQLCipher foreign_keys 失败")));

    // Materialize encrypted page 1 (salt + encrypted header) while leaving 0 user tables.
    execOrThrow(QStringLiteral("CREATE TABLE __quesail_sqlcipher_init (id INTEGER); DROP TABLE __quesail_sqlcipher_init;"),
                quesail::trText(QStringLiteral("初始化 SQLCipher 加密文件头失败")));

    api.close(db);
    db = nullptr;

    const QFileInfo info(absPath);
    if (!info.isFile() || info.size() < 100)
        failCipher(quesail::trText(QStringLiteral("未能生成有效的 SQLCipher 数据库文件。")));

    QFile checkFile(absPath);
    if (!checkFile.open(QIODevice::ReadOnly))
        failCipher(quesail::trText(QStringLiteral("无法校验新建的 SQLCipher 数据库文件头。")));
    const QByteArray header = checkFile.read(16);
    static const QByteArray kPlaintextSqliteMagic("SQLite format 3\0", 16);
    if (header == kPlaintextSqliteMagic) {
        failCipher(quesail::trText(
            QStringLiteral("检测到生成的文件为未加密 SQLite 格式，请确认指定的是 SQLCipher 动态库而非普通 SQLite 库。")));
    }
}

std::unique_ptr<Database> openSqlCipherDatabase(const ConnectionProfile &profile) {
    return std::make_unique<SqlCipherDatabase>(profile);
}

QString sqlCipherRekey(const ConnectionProfile &profile,
                       const QString &newPassphrase,
                       const Cancellation &cancel) {
    if (!profile.sqlite.sqlCipherEnabled)
        failCipher(quesail::trText(QStringLiteral("当前连接未启用 SQLCipher 加密。")));
    if (profile.readOnly || profile.sqlite.immutable)
        failCipher(quesail::trText(QStringLiteral("只读模式下不能修改 SQLCipher 密钥。")));
    if (newPassphrase.isEmpty())
        failCipher(quesail::trText(QStringLiteral("新密钥不能为空。")));
    auto db = openSqlCipherDatabase(profile);
    const QString sql = QStringLiteral("PRAGMA rekey = '%1'").arg(escapeSqlString(newPassphrase));
    const auto r = db->execute(sql, {1, 4096, 1024}, cancel);
    if (r.cancelled || (cancel && cancel->load()))
        failCipher(quesail::trText(QStringLiteral("操作已停止")));
    if (!r.error.isEmpty())
        failCipher(r.error);
    return quesail::trText(QStringLiteral("SQLCipher 密钥已更新（请同步更新连接凭据）。"));
}

} // namespace quesail
