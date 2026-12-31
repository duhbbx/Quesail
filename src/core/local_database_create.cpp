// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/local_database_create.hpp"

#include "quesail/driver_packages.hpp"
#include "quesail/firebird_embedded.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "sqlcipher_driver.hpp"
#ifdef QUESAIL_HAS_JDBC
#include "../drivers/jdbc_bridge.hpp"
#endif

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QUuid>
#include <sqlite3.h>
#include <stdexcept>

namespace quesail {

#ifdef QUESAIL_HAS_DUCKDB
void createDuckDbFileNative(const QString& absPath, const QStringList& initSql);
#endif
void createDuckDbFileWorker(const QString& absPath, int connectTimeoutSec, const Cancellation& cancel,
                            const QStringList& initSql);

namespace {

bool isDirectoryDatabase(DatabaseKind kind) {
    return kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby;
}

bool isPowerOfTwoInRange(int value, int minVal, int maxVal) {
    return value >= minVal && value <= maxVal && (value & (value - 1)) == 0;
}

bool isValidH2CompatMode(const QString& mode) {
    return mode.isEmpty() ||
           mode == QLatin1String("LEGACY") ||
           mode == QLatin1String("MySQL") ||
           mode == QLatin1String("PostgreSQL") ||
           mode == QLatin1String("Oracle");
}

QString effectiveAccessFormatVersion(const QString& raw) {
    const QString trimmed = raw.trimmed().toUpper();
    return trimmed.isEmpty() ? QStringLiteral("V2010") : trimmed;
}

bool isAccessMdbVersion(const QString& ver) {
    return ver == QLatin1String("V2003") || ver == QLatin1String("V2000");
}

bool isValidAccessFormatVersion(const QString& ver) {
    return ver == QLatin1String("V2010") ||
           ver == QLatin1String("V2007") ||
           ver == QLatin1String("V2003") ||
           ver == QLatin1String("V2000");
}

void removeDatabaseTarget(const QString& absPath, DatabaseKind driver) {
    const QFileInfo info(absPath);
    if (isDirectoryDatabase(driver)) {
        if (info.isDir())
            QDir(absPath).removeRecursively();
        else
            QFile::remove(absPath);
        return;
    }
    QFile::remove(absPath);
    if (driver == DatabaseKind::SQLite) {
        QFile::remove(absPath + QStringLiteral("-wal"));
        QFile::remove(absPath + QStringLiteral("-shm"));
        QFile::remove(absPath + QStringLiteral("-journal"));
    } else if (driver == DatabaseKind::DuckDb) {
        QFile::remove(absPath + QStringLiteral(".wal"));
    } else if (driver == DatabaseKind::H2 || driver == DatabaseKind::H2Legacy) {
        QString base = absPath;
        if (base.endsWith(QStringLiteral(".mv.db"), Qt::CaseInsensitive))
            base.chop(6);
        QFile::remove(base + QStringLiteral(".trace.db"));
        QFile::remove(base + QStringLiteral(".lock.db"));
    }
}

void execSqlitePragma(sqlite3* db, const char* sql) {
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
        const QString msg = err ? QString::fromUtf8(err) : QString::fromUtf8(sqlite3_errmsg(db));
        sqlite3_free(err);
        throw std::runtime_error(msg.toStdString());
    }
}

void createSqliteFile(const QString& absPath, const LocalDatabaseCreateOptions& options) {
    sqlite3* db = nullptr;
    const QByteArray encoded = QFile::encodeName(absPath);
    const int rc = sqlite3_open_v2(encoded.constData(), &db,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    const auto closeGuard = qScopeGuard([&] {
        if (db) {
            sqlite3_close_v2(db);
            db = nullptr;
        }
    });
    if (rc != SQLITE_OK || !db) {
        const QString msg = db ? QString::fromUtf8(sqlite3_errmsg(db))
                               : quesail::trText(QStringLiteral("无法创建 SQLite 数据库文件。"));
        throw std::runtime_error(msg.toStdString());
    }
    const QByteArray pageSql = QStringLiteral("PRAGMA page_size = %1;").arg(options.sqlitePageSize).toUtf8();
    execSqlitePragma(db, pageSql.constData());
    execSqlitePragma(db, options.sqliteJournalMode == SqliteJournalMode::Wal
                             ? "PRAGMA journal_mode = WAL;"
                             : "PRAGMA journal_mode = DELETE;");
    execSqlitePragma(db, options.sqliteForeignKeys
                             ? "PRAGMA foreign_keys = ON;"
                             : "PRAGMA foreign_keys = OFF;");
    execSqlitePragma(db, "PRAGMA user_version = 0;");
    sqlite3_close_v2(db);
    db = nullptr;

    const QFileInfo info(absPath);
    if (!info.isFile() || info.size() < 100)
        throw std::runtime_error(quesail::trText(QStringLiteral("未能生成有效的 SQLite 数据库文件头。")).toStdString());
}

QString stageExtensionFor(const LocalDatabaseCreateOptions& options) {
    if (options.driver == DatabaseKind::SQLite) return QStringLiteral(".db");
    if (options.driver == DatabaseKind::DuckDb) return QStringLiteral(".duckdb");
    if (options.driver == DatabaseKind::H2 || options.driver == DatabaseKind::H2Legacy) return QStringLiteral(".mv.db");
    if (options.driver == DatabaseKind::Firebird) return QStringLiteral(".fdb");
    if (options.driver == DatabaseKind::Access) {
        return isAccessMdbVersion(effectiveAccessFormatVersion(options.accessFormatVersion))
                   ? QStringLiteral(".mdb")
                   : QStringLiteral(".accdb");
    }
    return QString{};
}

bool duckDbDriverReady() {
    for (const auto& d : driverRegistry()) {
        if (d.id == DatabaseKind::DuckDb)
            return d.ready;
    }
    return false;
}

} // namespace

bool supportsLocalDatabaseCreation(DatabaseKind kind, bool fileMode) {
    return kind == DatabaseKind::SQLite ||
           kind == DatabaseKind::DuckDb ||
           kind == DatabaseKind::HsqlDb ||
           kind == DatabaseKind::Derby ||
           kind == DatabaseKind::H2Legacy ||
           kind == DatabaseKind::Access ||
           ((kind == DatabaseKind::H2 || kind == DatabaseKind::Firebird) && fileMode);
}

QString normalizeLocalDatabasePath(DatabaseKind kind, const QString& rawPath) {
    QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty())
        return {};

    if (isDirectoryDatabase(kind)) {
        while (trimmed.size() > 1 &&
               (trimmed.endsWith(QLatin1Char('/')) || trimmed.endsWith(QLatin1Char('\\')))) {
            trimmed.chop(1);
        }
        return QFileInfo(trimmed).absoluteFilePath();
    }
    if (kind == DatabaseKind::SQLite) {
        if (QFileInfo(trimmed).suffix().isEmpty())
            trimmed += QStringLiteral(".db");
    } else if (kind == DatabaseKind::DuckDb) {
        if (QFileInfo(trimmed).suffix().isEmpty())
            trimmed += QStringLiteral(".duckdb");
    } else if (kind == DatabaseKind::Firebird) {
        if (QFileInfo(trimmed).suffix().isEmpty())
            trimmed += QStringLiteral(".fdb");
    } else if (kind == DatabaseKind::Access) {
        if (QFileInfo(trimmed).suffix().isEmpty())
            trimmed += QStringLiteral(".accdb");
    } else if (kind == DatabaseKind::H2 || kind == DatabaseKind::H2Legacy) {
        while (trimmed.endsWith(QStringLiteral(".mv.db"), Qt::CaseInsensitive))
            trimmed.chop(6);
        if (trimmed.endsWith(QStringLiteral(".mv"), Qt::CaseInsensitive))
            trimmed.chop(3);
        if (trimmed.isEmpty())
            return {};
        trimmed += QStringLiteral(".mv.db");
    }
    return QFileInfo(trimmed).absoluteFilePath();
}

QString normalizeLocalDatabasePathForOptions(const LocalDatabaseCreateOptions& options) {
    if (options.driver == DatabaseKind::Access) {
        QString trimmed = options.targetPath.trimmed();
        if (trimmed.isEmpty())
            return {};
        if (QFileInfo(trimmed).suffix().isEmpty()) {
            const QString ver = effectiveAccessFormatVersion(options.accessFormatVersion);
            trimmed += isAccessMdbVersion(ver) ? QStringLiteral(".mdb") : QStringLiteral(".accdb");
        }
        return QFileInfo(trimmed).absoluteFilePath();
    }
    return normalizeLocalDatabasePath(options.driver, options.targetPath);
}

QString suggestedConnectionNameForLocalPath(DatabaseKind kind, const QString& path) {
    const QString normalized = normalizeLocalDatabasePath(kind, path);
    if (normalized.isEmpty())
        return {};
    QString name = QFileInfo(normalized).fileName();
    if (isDirectoryDatabase(kind))
        return name.trimmed();
    if (kind == DatabaseKind::H2 || kind == DatabaseKind::H2Legacy) {
        while (name.endsWith(QStringLiteral(".mv.db"), Qt::CaseInsensitive))
            name.chop(6);
    } else {
        for (const QString& ext : {QStringLiteral(".sqlite3"), QStringLiteral(".sqlite"),
                                   QStringLiteral(".duckdb"), QStringLiteral(".fdb"),
                                   QStringLiteral(".gdb"), QStringLiteral(".accdb"),
                                   QStringLiteral(".mdb"), QStringLiteral(".db")}) {
            if (name.endsWith(ext, Qt::CaseInsensitive)) {
                name.chop(ext.size());
                break;
            }
        }
    }
    return name.trimmed();
}

QString sanitizeImportTableName(const QString& filePath, const QSet<QString>& usedLowerNames) {
    QString base = QFileInfo(filePath).completeBaseName();
    static const QRegularExpression nonIdent(QStringLiteral("[^A-Za-z0-9_]+"));
    base.replace(nonIdent, QStringLiteral("_"));
    while (base.startsWith(QLatin1Char('_')))
        base.remove(0, 1);
    while (base.endsWith(QLatin1Char('_')))
        base.chop(1);
    if (base.isEmpty() || base.at(0).isDigit())
        base.prepend(QStringLiteral("t_"));
    if (base.size() > 64)
        base.truncate(64);
    QString candidate = base;
    int suffix = 2;
    while (usedLowerNames.contains(candidate.toLower()))
        candidate = QStringLiteral("%1_%2").arg(base).arg(suffix++);
    return candidate;
}

QString buildDuckDbFileImportSql(const QString& filePath, const QString& tableName) {
    const QString trimmedPath = filePath.trimmed();
    const QString trimmedTable = tableName.trimmed();
    if (trimmedPath.isEmpty() || trimmedTable.isEmpty() ||
        trimmedPath.contains(QChar(0)) || trimmedTable.contains(QChar(0)))
        return {};
    const QString suffix = QFileInfo(trimmedPath).suffix().toLower();
    QString reader;
    if (suffix == QLatin1String("parquet"))
        reader = QStringLiteral("read_parquet");
    else if (suffix == QLatin1String("json") || suffix == QLatin1String("ndjson") || suffix == QLatin1String("jsonl"))
        reader = QStringLiteral("read_json_auto");
    else if (suffix == QLatin1String("csv") || suffix == QLatin1String("tsv"))
        reader = QStringLiteral("read_csv_auto");
    else
        return {};

    QString escapedTable = trimmedTable;
    escapedTable.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    QString escapedPath = QFileInfo(trimmedPath).absoluteFilePath();
    escapedPath.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("CREATE TABLE \"%1\" AS SELECT * FROM %2('%3');")
        .arg(escapedTable, reader, escapedPath);
}

ConnectionProfile buildCreatedLocalConnectionProfile(const LocalDatabaseCreateOptions& options,
                                                     const LocalDatabaseCreateResult& result,
                                                     const QString& connectionName,
                                                     const QString& groupId) {
    ConnectionProfile p;
    p.driver = options.driver;
    const QString trimmedName = connectionName.trimmed();
    p.name = trimmedName.isEmpty()
                 ? suggestedConnectionNameForLocalPath(options.driver, result.normalizedPath)
                 : trimmedName;
    p.groupId = groupId;
    p.tls = false;
    p.readOnly = false;
    p.savePassword = false;

    if (options.driver == DatabaseKind::SQLite) {
        p.database = result.normalizedPath;
        if (options.sqliteEncrypt) {
            p.sqlite.sqlCipherEnabled = true;
            p.sqlite.sqlCipherCompatibility = options.sqlCipherCompatibility;
            p.sqlite.sqlCipherKdfIter = options.sqlCipherKdfIter;
            p.sqlite.sqlCipherPageSize = options.sqlCipherPageSize;
            p.sqlite.sqlCipherLibraryPath = options.sqlCipherLibraryPath.trimmed();
            p.sqlite.foreignKeys = options.sqliteForeignKeys;
            p.sqlite.journalMode = (options.sqliteJournalMode == SqliteJournalMode::Wal)
                                       ? QStringLiteral("WAL")
                                       : QStringLiteral("DELETE");
            p.credentialSource = CredentialSource::Prompt;
            p.savePassword = false;
        } else {
            p.credentialSource = CredentialSource::Passwordless;
            if (options.sqliteForeignKeys)
                p.advanced.initialSql = QStringLiteral("PRAGMA foreign_keys = ON;");
        }
    } else if (options.driver == DatabaseKind::DuckDb) {
        p.database = result.normalizedPath;
        p.credentialSource = CredentialSource::Passwordless;
    } else if (options.driver == DatabaseKind::Access) {
        p.database = result.normalizedPath;
        p.readOnly = false;
        p.jdbcDriverJar = options.jdbcDriverJar;
        p.credentialSource = CredentialSource::Passwordless;
    } else if (options.driver == DatabaseKind::Firebird) {
        const QString fbUser = options.user.trimmed();
        p.firebirdEmbedded = true;
        p.firebirdEmbeddedRoot = options.firebirdEmbeddedRoot.trimmed();
        p.database = result.normalizedPath;
        p.user = (fbUser.isEmpty() || fbUser.compare(QStringLiteral("sa"), Qt::CaseInsensitive) == 0)
                     ? QStringLiteral("SYSDBA")
                     : fbUser;
        p.credentialSource = CredentialSource::Passwordless;
        p.host.clear();
        p.port = 0;
    } else if (options.driver == DatabaseKind::H2) {
        p.h2File = true;
        p.database = result.normalizedPath;
        p.user = options.user.isEmpty() ? QStringLiteral("sa") : options.user;
        p.credentialSource = options.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
        if (!options.h2CompatibilityMode.isEmpty())
            p.advanced.extraOptions = QStringLiteral("MODE=") + options.h2CompatibilityMode;
    } else if (options.driver == DatabaseKind::H2Legacy) {
        p.jdbcConnectionUrl = result.connectionUrl;
        p.jdbcDriverClass = result.driverClass.isEmpty()
                                ? QStringLiteral("org.h2.Driver")
                                : result.driverClass;
        p.jdbcDriverJar = options.jdbcDriverJar;
        p.user = options.user.isEmpty() ? QStringLiteral("sa") : options.user;
        p.credentialSource = options.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
    } else if (isDirectoryDatabase(options.driver)) {
        p.jdbcConnectionUrl = result.connectionUrl;
        p.jdbcDriverClass = result.driverClass;
        p.jdbcDriverJar = options.jdbcDriverJar;
        p.user = options.user;
        p.credentialSource = options.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
    }
    return p;
}

LocalDatabaseCreateResult preflightLocalDatabaseCreate(const LocalDatabaseCreateOptions& options) {
    const bool h2 = options.driver == DatabaseKind::H2 || options.driver == DatabaseKind::H2Legacy;
    const bool access = options.driver == DatabaseKind::Access;
    const bool fb = options.driver == DatabaseKind::Firebird;
    const bool dirDb = isDirectoryDatabase(options.driver);
    if (!supportsLocalDatabaseCreation(options.driver, h2 || fb)) {
        return {false, {}, quesail::trText(QStringLiteral("当前数据库类型暂不支持新建空本地数据库。"))};
    }

    const QString raw = options.targetPath.trimmed();
    if (raw.isEmpty()) {
        return {false, {}, quesail::trText(QStringLiteral("请选择新数据库文件的保存路径。"))};
    }
    if (raw.contains(QChar(0))) {
        return {false, {}, quesail::trText(QStringLiteral("数据库文件路径包含非法字符。"))};
    }
    if ((h2 || access || dirDb) && (raw.contains(QLatin1Char(';')) || raw.contains(QLatin1Char('\\')))) {
        return {false, {}, quesail::trText(QStringLiteral("嵌入式 JDBC 路径不能包含选项分隔符（; 或 \\）。"))};
    }
    if (access && raw.startsWith(QStringLiteral("//"))) {
        return {false, {}, quesail::trText(QStringLiteral("Access 文件路径不能以 // 开头。"))};
    }

    const QString normalized = normalizeLocalDatabasePathForOptions(options);
    if (normalized.isEmpty()) {
        return {false, {}, quesail::trText(QStringLiteral("数据库文件路径无效。"))};
    }
    if (access && normalized.startsWith(QStringLiteral("//"))) {
        return {false, normalized, quesail::trText(QStringLiteral("Access 文件路径不能以 // 开头。"))};
    }

    const QFileInfo info(normalized);
    if (!dirDb && info.isDir()) {
        return {false, normalized, quesail::trText(QStringLiteral("目标路径是一个目录，请填写具体文件名。"))};
    }
    if (dirDb && info.isFile()) {
        return {false, normalized, quesail::trText(QStringLiteral("目标路径已存在同名文件，请更换数据库名称。"))};
    }

    const QFileInfo parentInfo(info.absolutePath());
    if (!parentInfo.exists() || !parentInfo.isDir()) {
        return {false, normalized, quesail::trText(QStringLiteral("保存目录不存在，请先选择有效的目录。"))};
    }
    if (!parentInfo.isWritable()) {
        return {false, normalized, quesail::trText(QStringLiteral("保存目录不可写，请更换目录或检查权限。"))};
    }
    if (info.exists() && !options.overwriteExisting) {
        return {false, normalized,
                dirDb ? quesail::trText(QStringLiteral("目标目录已存在，请更换名称或确认覆盖。"))
                      : quesail::trText(QStringLiteral("目标文件已存在，请更换路径或确认覆盖。"))};
    }

    if (options.driver == DatabaseKind::SQLite) {
        if (!isPowerOfTwoInRange(options.sqlitePageSize, 512, 65536)) {
            return {false, normalized, quesail::trText(QStringLiteral("SQLite 页大小须为 512 到 65536 之间的 2 的幂。"))};
        }
        if (options.sqliteEncrypt) {
            if (options.password.isEmpty()) {
                return {false, normalized, quesail::trText(QStringLiteral("请填写 SQLCipher 加密密钥。"))};
            }
            SqlCipherSessionOptions sessOpt;
            sessOpt.cipherCompatibility = options.sqlCipherCompatibility;
            sessOpt.kdfIter = options.sqlCipherKdfIter;
            sessOpt.cipherPageSize = options.sqlCipherPageSize;
            QString optErr;
            if (buildSqlCipherSessionPragmas(sessOpt, &optErr).isEmpty()) {
                return {false, normalized, optErr};
            }
            if (probeSqlCipherLibraryPath(options.sqlCipherLibraryPath).isEmpty()) {
                return {false, normalized,
                        quesail::trText(QStringLiteral("未检测到 SQLCipher 动态库（libsqlcipher）。可点击「一键下载 SQLCipher 驱动」自动安装，或在下方指定本地路径。"))};
            }
        }
    } else if (options.driver == DatabaseKind::DuckDb) {
        if (!duckDbDriverReady()) {
            return {false, normalized, quesail::trText(QStringLiteral("请先在驱动管理中安装 DuckDB 驱动。"))};
        }
        for (const QString& importFile : options.duckDbImportFiles) {
            const QFileInfo fi(importFile.trimmed());
            if (!fi.isFile() || !fi.isReadable()) {
                return {false, normalized,
                        quesail::trText(QStringLiteral("无法读取待导入的数据文件：%1")).arg(importFile)};
            }
            if (buildDuckDbFileImportSql(importFile, QStringLiteral("t")).isEmpty()) {
                return {false, normalized,
                        quesail::trText(QStringLiteral("不支持的数据文件格式（仅支持 CSV/TSV/Parquet/JSON）：%1")).arg(importFile)};
            }
        }
    } else if (fb) {
        if (!isPowerOfTwoInRange(options.firebirdPageSize, 4096, 32768)) {
            return {false, normalized, quesail::trText(QStringLiteral("Firebird 页大小须为 4096 到 32768 之间的 2 的幂。"))};
        }
        const auto probe = probeFirebirdEmbeddedRuntime(options.firebirdEmbeddedRoot);
        if (!probe.available)
            return {false, normalized, probe.detail};
    } else if (h2 || access || dirDb) {
        if (h2 && !isValidH2CompatMode(options.h2CompatibilityMode)) {
            return {false, normalized, quesail::trText(QStringLiteral("不支持的 H2 兼容模式。"))};
        }
        if (access) {
            const QString ver = effectiveAccessFormatVersion(options.accessFormatVersion);
            if (!isValidAccessFormatVersion(ver)) {
                return {false, normalized, quesail::trText(QStringLiteral("不支持的 Access 数据库文件版本。"))};
            }
            if (isAccessMdbVersion(ver) && !normalized.endsWith(QStringLiteral(".mdb"), Qt::CaseInsensitive)) {
                return {false, normalized, quesail::trText(QStringLiteral("Access 2000/2003 格式需使用 .mdb 扩展名。"))};
            }
            if (!isAccessMdbVersion(ver) && !normalized.endsWith(QStringLiteral(".accdb"), Qt::CaseInsensitive)) {
                return {false, normalized, quesail::trText(QStringLiteral("Access 2007/2010+ 格式需使用 .accdb 扩展名。"))};
            }
        }
#ifdef QUESAIL_HAS_JDBC
        if (!jdbcBridgeSupported()) {
            return {false, normalized, quesail::trText(QStringLiteral("当前平台不支持嵌入式 JDBC 运行时。"))};
        }
        const QString jar = jdbcJarPath(options.driver, options.jdbcDriverJar);
        if (jar.isEmpty() || !QFileInfo(jar).isFile()) {
            const QString name = options.driver == DatabaseKind::H2 ? QStringLiteral("H2")
                               : options.driver == DatabaseKind::H2Legacy ? QStringLiteral("H2 2.1 Legacy")
                               : options.driver == DatabaseKind::Access ? QStringLiteral("Microsoft Access (UCanAccess)")
                               : options.driver == DatabaseKind::HsqlDb ? QStringLiteral("HSQLDB")
                               : QStringLiteral("Apache Derby");
            return {false, normalized,
                    quesail::trText(QStringLiteral("请先在驱动管理中下载或导入 %1 JDBC 驱动。")).arg(name)};
        }
#else
        return {false, normalized, quesail::trText(QStringLiteral("当前构建未启用嵌入式 JDBC 支持。"))};
#endif
    }

    return {true, normalized, quesail::trText(QStringLiteral("路径可写且驱动就绪，点击「创建并保存」将创建空数据库。"))};
}

LocalDatabaseCreateResult createLocalDatabase(const LocalDatabaseCreateOptions& options,
                                              const Cancellation& cancel) {
    if (cancel && cancel->load())
        return {false, {}, quesail::trText(QStringLiteral("操作已取消"))};

    const auto check = preflightLocalDatabaseCreate(options);
    if (!check.ok)
        return check;

    const bool dirDb = isDirectoryDatabase(options.driver);
    const QString normalized = check.normalizedPath;
    const QFileInfo targetInfo(normalized);
    const QString stageName = QStringLiteral(".quesail-new-%1%2")
                                  .arg(QUuid::createUuid().toString(QUuid::Id128),
                                       stageExtensionFor(options));
    const QString stagePath = QDir(targetInfo.absolutePath()).filePath(stageName);
    bool committed = false;
    const auto cleanup = qScopeGuard([&] {
        if (!committed)
            removeDatabaseTarget(stagePath, options.driver);
    });

    try {
        LocalDatabaseCreateResult out;
        out.normalizedPath = normalized;

        if (options.driver == DatabaseKind::SQLite) {
            if (options.sqliteEncrypt) {
                createSqlCipherDatabaseFile(
                    stagePath, options.password,
                    options.sqlCipherCompatibility, options.sqlCipherKdfIter, options.sqlCipherPageSize,
                    options.sqliteJournalMode == SqliteJournalMode::Wal,
                    options.sqliteForeignKeys, options.sqlCipherLibraryPath);
            } else {
                createSqliteFile(stagePath, options);
            }
        } else if (options.driver == DatabaseKind::DuckDb) {
            QStringList initSql;
            QSet<QString> usedLower;
            for (const QString& file : options.duckDbImportFiles) {
                const QString table = sanitizeImportTableName(file, usedLower);
                usedLower.insert(table.toLower());
                const QString sql = buildDuckDbFileImportSql(file, table);
                if (sql.isEmpty())
                    throw std::runtime_error(quesail::trText(QStringLiteral("不支持的数据文件格式：%1")).arg(file).toStdString());
                initSql.append(sql);
                out.importedTables.append(table);
            }
#ifdef QUESAIL_HAS_DUCKDB
            createDuckDbFileNative(stagePath, initSql);
#else
            createDuckDbFileWorker(stagePath, options.connectTimeoutSeconds, cancel, initSql);
#endif
        } else if (options.driver == DatabaseKind::Access) {
#ifdef QUESAIL_HAS_JDBC
            ConnectionProfile p;
            p.driver = DatabaseKind::Access;
            p.database = stagePath;
            p.jdbcDriverJar = options.jdbcDriverJar;
            p.advanced.connectTimeout = options.connectTimeoutSeconds;
            p.advanced.readTimeout = options.connectTimeoutSeconds;
            createAccessLocalDatabaseFile(p, effectiveAccessFormatVersion(options.accessFormatVersion), cancel);
#else
            throw std::runtime_error(quesail::trText(QStringLiteral("当前构建未启用嵌入式 JDBC 支持。")).toStdString());
#endif
        } else if (options.driver == DatabaseKind::Firebird) {
            const QString fbUser = options.user.trimmed();
            const QString effUser =
                (fbUser.isEmpty() || fbUser.compare(QStringLiteral("sa"), Qt::CaseInsensitive) == 0)
                    ? QStringLiteral("SYSDBA")
                    : fbUser;
            createFirebirdEmbeddedDatabaseFile(
                stagePath, effUser, options.firebirdCharset, options.firebirdPageSize,
                options.firebirdEmbeddedRoot, cancel);
        } else if (options.driver == DatabaseKind::H2 || options.driver == DatabaseKind::H2Legacy) {
#ifdef QUESAIL_HAS_JDBC
            ConnectionProfile p;
            p.driver = options.driver;
            p.h2File = (options.driver == DatabaseKind::H2);
            p.database = stagePath;
            p.user = options.user.isEmpty() ? QStringLiteral("sa") : options.user;
            p.password = options.password;
            p.jdbcDriverJar = options.jdbcDriverJar;
            p.advanced.connectTimeout = options.connectTimeoutSeconds;
            p.advanced.readTimeout = options.connectTimeoutSeconds;
            createH2LocalDatabaseFile(p, options.h2CompatibilityMode, cancel);
            if (options.driver == DatabaseKind::H2Legacy) {
                QString base = normalized;
                if (base.endsWith(QStringLiteral(".mv.db"), Qt::CaseInsensitive))
                    base.chop(6);
                const QString mode = options.h2CompatibilityMode.trimmed();
                const QString modeClause = mode.isEmpty() ? QString{} : (QStringLiteral(";MODE=") + mode);
                out.driverClass = QStringLiteral("org.h2.Driver");
                out.connectionUrl = QStringLiteral("jdbc:h2:file:") + base + modeClause +
                                    QStringLiteral(";IFEXISTS=TRUE;AUTO_SERVER=TRUE");
            }
#else
            throw std::runtime_error(quesail::trText(QStringLiteral("当前构建未启用嵌入式 JDBC 支持。")).toStdString());
#endif
        } else if (options.driver == DatabaseKind::HsqlDb) {
#ifdef QUESAIL_HAS_JDBC
            const QString dbName = targetInfo.fileName();
            ConnectionProfile p;
            p.driver = DatabaseKind::HsqlDb;
            p.user = options.user.isEmpty() ? QStringLiteral("SA") : options.user;
            p.password = options.password;
            p.jdbcDriverJar = options.jdbcDriverJar;
            p.advanced.connectTimeout = options.connectTimeoutSeconds;
            p.advanced.readTimeout = options.connectTimeoutSeconds;
            createHsqlDbLocalDatabaseFiles(p, stagePath, dbName, cancel);
            out.driverClass = QStringLiteral("org.hsqldb.jdbc.JDBCDriver");
            out.connectionUrl = QStringLiteral("jdbc:hsqldb:file:") +
                                QDir(normalized).filePath(dbName) + QStringLiteral(";ifexists=true");
#else
            throw std::runtime_error(quesail::trText(QStringLiteral("当前构建未启用嵌入式 JDBC 支持。")).toStdString());
#endif
        } else if (options.driver == DatabaseKind::Derby) {
#ifdef QUESAIL_HAS_JDBC
            ConnectionProfile p;
            p.driver = DatabaseKind::Derby;
            p.user = options.user;
            p.password = options.password;
            p.jdbcDriverJar = options.jdbcDriverJar;
            p.advanced.connectTimeout = options.connectTimeoutSeconds;
            p.advanced.readTimeout = options.connectTimeoutSeconds;
            createDerbyLocalDatabaseDir(p, stagePath, cancel);
            out.driverClass = QStringLiteral("org.apache.derby.jdbc.EmbeddedDriver");
            out.connectionUrl = QStringLiteral("jdbc:derby:") + normalized;
#else
            throw std::runtime_error(quesail::trText(QStringLiteral("当前构建未启用嵌入式 JDBC 支持。")).toStdString());
#endif
        }

        if (cancel && cancel->load())
            return {false, normalized, quesail::trText(QStringLiteral("操作已取消"))};

        if (QFileInfo::exists(normalized)) {
            if (!options.overwriteExisting) {
                return {false, normalized,
                        dirDb ? quesail::trText(QStringLiteral("目标目录已存在，请更换名称或确认覆盖。"))
                              : quesail::trText(QStringLiteral("目标文件已存在，请更换路径或确认覆盖。"))};
            }
            removeDatabaseTarget(normalized, options.driver);
        }

        const bool moved = dirDb ? QDir().rename(stagePath, normalized) : QFile::rename(stagePath, normalized);
        if (!moved) {
            return {false, normalized,
                    quesail::trText(QStringLiteral("无法将新建的数据库移动到目标位置：%1")).arg(normalized)};
        }
        if (!dirDb) {
            QString stageBase = stagePath;
            if ((options.driver == DatabaseKind::H2 || options.driver == DatabaseKind::H2Legacy) &&
                stageBase.endsWith(QStringLiteral(".mv.db"), Qt::CaseInsensitive))
                stageBase.chop(6);
            if (options.driver == DatabaseKind::SQLite) {
                QFile::remove(stagePath + QStringLiteral("-wal"));
                QFile::remove(stagePath + QStringLiteral("-shm"));
                QFile::remove(stagePath + QStringLiteral("-journal"));
            } else if (options.driver == DatabaseKind::DuckDb) {
                QFile::remove(stagePath + QStringLiteral(".wal"));
            } else if (options.driver == DatabaseKind::H2 || options.driver == DatabaseKind::H2Legacy) {
                QFile::remove(stageBase + QStringLiteral(".trace.db"));
                QFile::remove(stageBase + QStringLiteral(".lock.db"));
            }
        }

        const QFileInfo finalInfo(normalized);
        const bool validOutput = dirDb ? finalInfo.isDir() : (finalInfo.isFile() && finalInfo.size() > 0);
        if (!validOutput) {
            return {false, normalized, quesail::trText(QStringLiteral("新建数据库为空或未成功落盘。"))};
        }
        committed = true;
        out.ok = true;
        out.message = out.importedTables.isEmpty()
                          ? quesail::trText(QStringLiteral("空数据库已创建。"))
                          : quesail::trText(QStringLiteral("数据库已创建并导入 %1 张表。")).arg(out.importedTables.size());
        return out;
    } catch (const std::exception& error) {
        return {false, normalized, QString::fromUtf8(error.what())};
    } catch (...) {
        return {false, normalized, quesail::trText(QStringLiteral("创建本地数据库时发生未知错误。"))};
    }
}

} // namespace quesail
