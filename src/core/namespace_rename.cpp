// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "namespace_rename_internal.hpp"

#include "quesail/database_clone.hpp"
#include "quesail/i18n.hpp"
#include "quesail/object_management.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <algorithm>
#include <sqlite3.h>
#include <stdexcept>

namespace quesail::ns_rename_internal {

bool isPgFamily(DatabaseKind kind) {
    return usesPostgresCompatibleSql(kind) ||
           isDistributedPostgres(kind) ||
           usesPostgresCatalogDdl(kind) ||
           kind == DatabaseKind::Doltgres ||
           kind == DatabaseKind::Redshift ||
           kind == DatabaseKind::Hologres;
}

bool isLocalFileDatabase(DatabaseKind kind) {
    return kind == DatabaseKind::SQLite || kind == DatabaseKind::DuckDb;
}

bool isCaseSensitiveIdent(DatabaseKind kind) {
    return kind == DatabaseKind::ClickHouse || kind == DatabaseKind::SQLite;
}

sql::Dialect lexicalDialectForRename(DatabaseKind kind) {
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == DatabaseKind::SingleStore)
        return sql::Dialect::MySQL;
    if (isPgFamily(kind) || kind == DatabaseKind::DuckDb)
        return sql::Dialect::PostgreSQL;
    if (kind == DatabaseKind::SQLite)
        return sql::Dialect::SQLite;
    if (kind == DatabaseKind::SQLServer)
        return sql::Dialect::SQLServer;
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::YashanDb)
        return sql::Dialect::Oracle;
    if (kind == DatabaseKind::ClickHouse)
        return sql::Dialect::ClickHouse;
    if (kind == DatabaseKind::Snowflake)
        return sql::Dialect::Snowflake;
    if (isTrinoFamily(kind))
        return sql::Dialect::Trino;
    if (isH2Family(kind))
        return sql::Dialect::H2;
    if (kind == DatabaseKind::HsqlDb)
        return sql::Dialect::HsqlDb;
    return sql::Dialect::PostgreSQL;
}

QString quoteIdent(const QString &name, DatabaseKind kind) {
    if (kind == DatabaseKind::SQLServer) {
        QString esc = name;
        esc.replace(QStringLiteral("]"), QStringLiteral("]]"));
        return QLatin1Char('[') + esc + QLatin1Char(']');
    }
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == DatabaseKind::ClickHouse) {
        QString esc = name;
        esc.replace(QStringLiteral("`"), QStringLiteral("``"));
        return QLatin1Char('`') + esc + QLatin1Char('`');
    }
    QString esc = name;
    esc.replace(QStringLiteral("\""), QStringLiteral("\"\""));
    return QLatin1Char('"') + esc + QLatin1Char('"');
}

QString escapeLiteral(const QString &raw) {
    QString esc = raw;
    esc.replace(QStringLiteral("'"), QStringLiteral("''"));
    return QLatin1Char('\'') + esc + QLatin1Char('\'');
}

QString redactSecret(QString text, const QString &secret) {
    if (!secret.isEmpty())
        text.replace(secret, QStringLiteral("[redacted]"));
    return text;
}

QString stripDefinerClause(const QString &ddl) {
    static const QRegularExpression re(
        QStringLiteral("\\bDEFINER\\s*=\\s*(?:`[^`]*`|\"[^\"]*\"|'[^']*'|[^\\s@]+)\\s*@\\s*(?:`[^`]*`|\"[^\"]*\"|'[^']*'|[^\\s]+)\\s*"),
        QRegularExpression::CaseInsensitiveOption);
    QString out = ddl;
    out.replace(re, QString());
    static const QRegularExpression sqlSecRe(
        QStringLiteral("\\bSQL\\s+SECURITY\\s+DEFINER\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (out != ddl)
        out.replace(sqlSecRe, QStringLiteral("SQL SECURITY INVOKER"));
    return out;
}

QString validateTargetNamespaceName(DatabaseKind kind,
                                    NamespaceKind nsKind,
                                    const QString &oldName,
                                    const QString &newName) {
    const QString oldTrimmed = oldName.trimmed();
    const QString newTrimmed = newName.trimmed();
    if (oldTrimmed.isEmpty() || newTrimmed.isEmpty())
        return trText("原名称与目标名称均不能为空。");
    if (oldTrimmed == newTrimmed)
        return trText("新旧名称相同，无需重命名。");
    if (newTrimmed.contains(QChar::Null))
        return trText("名称不能包含空字符。");

    if (nsKind == NamespaceKind::Database && isLocalFileDatabase(kind)) {
        if (!QFileInfo(newTrimmed).isAbsolute())
            return trText("本地数据库文件重命名需要完整的绝对路径。");
        return {};
    }

    if (isMySqlFamily(kind) && nsKind == NamespaceKind::Database) {
        if (newTrimmed.contains(QLatin1Char('/')) ||
            newTrimmed.contains(QLatin1Char('\\')) ||
            newTrimmed.contains(QLatin1Char('.')) ||
            newTrimmed.endsWith(QLatin1Char(' '))) {
            return trText("MySQL 数据库名称不能包含 /、\\、. 或以空格结尾。");
        }
    }

    if (isProtectedNamespaceForRename(kind, nsKind, oldTrimmed))
        return trText("系统内置或受保护命名空间（%1）不允许重命名。").arg(oldTrimmed);

    if (isProtectedNamespaceForRename(kind, nsKind, newTrimmed))
        return trText("目标名称（%1）为系统保留名称，不可使用。").arg(newTrimmed);

    const bool pgBytes = isPgFamily(kind) || kind == DatabaseKind::Db2 || kind == DatabaseKind::Dameng;
    const int maxLen = isPgFamily(kind) ? 63
        : isH2Family(kind) ? 256
        : kind == DatabaseKind::Snowflake ? 255
        : (kind == DatabaseKind::SQLServer || pgBytes) ? 128
        : 64;
    const int actualLen = pgBytes ? int(newTrimmed.toUtf8().size()) : int(newTrimmed.size());
    if (actualLen > maxLen) {
        return trText("目标名称过长；此数据库允许最多 %1 %2。")
            .arg(maxLen)
            .arg(pgBytes ? trText("字节") : trText("字符"));
    }
    return {};
}

QString chooseMaintenanceDatabase(const ConnectionProfile &profile,
                                  const QString &targetDb) {
    const DatabaseKind kind = profile.driver;
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("master");
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind))
        return {};
    if (kind == DatabaseKind::ClickHouse)
        return targetDb.compare(QLatin1String("default"), Qt::CaseInsensitive) == 0
            ? QStringLiteral("system") : QStringLiteral("default");
    if (isPgFamily(kind)) {
        QStringList avoid{targetDb};
        return selectPostgresAdminDatabase(profile.database, avoid);
    }
    return profile.database;
}

ConnectionProfile adminProfileForNamespace(const ConnectionProfile &base,
                                           NamespaceKind nsKind,
                                           const QString &targetName) {
    ConnectionProfile admin = base;
    admin.advanced.initialSql.clear();
    if (nsKind == NamespaceKind::Database) {
        const QString maint = chooseMaintenanceDatabase(base, targetName);
        if (isMySqlFamily(base.driver) || isAnalyticalMySql(base.driver)) {
            admin.database.clear();
        } else if (base.driver == DatabaseKind::SQLServer ||
                   base.driver == DatabaseKind::ClickHouse ||
                   isPgFamily(base.driver)) {
            if (!maint.isEmpty())
                admin.database = maint;
        }
    }
    if (base.driver == DatabaseKind::TimescaleDb && nsKind == NamespaceKind::Database)
        admin.driver = DatabaseKind::PostgreSQL;
    return admin;
}

QueryLimits renameMetaLimits() {
    return QueryLimits::forMetadata(10000);
}

void recordStep(NamespaceRenameReport &report,
                const QString &stage,
                const QString &objectName,
                bool succeeded,
                bool warning,
                qint64 rowsVerified,
                const QString &message,
                const QString &sql) {
    NamespaceRenameStepResult step;
    step.stage = stage;
    step.objectName = objectName;
    step.succeeded = succeeded;
    step.warning = warning;
    step.rowsVerified = rowsVerified;
    step.message = message;
    step.sql = sql;
    report.steps.push_back(step);
    if (!succeeded && !warning)
        ++report.failedSteps;
}

void finalizeRenameReport(NamespaceRenameReport &report,
                          qint64 elapsedMs) {
    report.elapsedMs = elapsedMs;
    QStringList exportParts;
    if (!report.rollbackSqls.isEmpty()) {
        exportParts.push_back(trText("-- 回滚参考 SQL"));
        exportParts.append(report.rollbackSqls);
    }
    for (const auto &step : report.steps) {
        if (!step.succeeded && !step.sql.trimmed().isEmpty()) {
            exportParts.push_back(QStringLiteral("-- [%1] %2: %3\n%4")
                                      .arg(step.stage, step.objectName, step.message, step.sql.trimmed()));
        }
    }
    report.failedSqlExport = exportParts.join(QStringLiteral("\n\n"));

    if (report.cancelled) {
        report.succeeded = false;
        report.partial = report.objectsMigrated > 0 || report.tablesVerified > 0;
        report.summary = trText("重命名已取消（已迁移 %1 项，已校验 %2 张表）。")
                             .arg(report.objectsMigrated)
                             .arg(report.tablesVerified);
        return;
    }

    if (report.failedSteps == 0) {
        report.succeeded = true;
        bool hasWarn = false;
        for (const auto &step : report.steps) {
            if (step.warning) {
                hasWarn = true;
                break;
            }
        }
        report.partial = hasWarn;
        if (report.oldNamespaceDropped) {
            report.summary = trText("重命名完成：%1 → %2（策略：%3，耗时 %4，原命名空间已清理）。")
                                 .arg(report.oldName, report.newName,
                                      namespaceRenameStrategyLabel(report.strategyUsed),
                                      formatElapsedDuration(elapsedMs));
        } else if (report.strategyUsed == NamespaceRenameStrategy::NativeDdl ||
                   report.strategyUsed == NamespaceRenameStrategy::LocalFileRename) {
            report.summary = trText("重命名完成：%1 → %2（策略：%3，耗时 %4）。")
                                 .arg(report.oldName, report.newName,
                                      namespaceRenameStrategyLabel(report.strategyUsed),
                                      formatElapsedDuration(elapsedMs));
        } else {
            report.summary = trText("重命名完成：%1 → %2（策略：%3，已校验 %4 张表，原命名空间已保留，耗时 %5）。")
                                 .arg(report.oldName, report.newName,
                                      namespaceRenameStrategyLabel(report.strategyUsed))
                                 .arg(report.tablesVerified)
                                 .arg(formatElapsedDuration(elapsedMs));
        }
    } else {
        report.succeeded = false;
        report.partial = report.objectsMigrated > 0 || report.tablesVerified > 0;
        report.summary = trText("重命名未完全成功：%1 → %2（失败 %3 项，耗时 %4，原数据已尽量保留）。")
                             .arg(report.oldName, report.newName)
                             .arg(report.failedSteps)
                             .arg(formatElapsedDuration(elapsedMs));
        for (const auto &step : report.steps) {
            if (!step.succeeded && !step.message.trimmed().isEmpty()) {
                report.summary += QStringLiteral(" — ") + step.message.trimmed();
                break;
            }
        }
    }
}

bool isProtectedDbName(DatabaseKind kind, const QString &lower) {
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind)) {
        return QStringList{
            QStringLiteral("mysql"),
            QStringLiteral("information_schema"),
            QStringLiteral("performance_schema"),
            QStringLiteral("sys"),
            QStringLiteral("oceanbase"),
            QStringLiteral("__internal_schema")
        }.contains(lower);
    }
    if (isPgFamily(kind)) {
        return QStringList{
            QStringLiteral("template0"),
            QStringLiteral("template1"),
            QStringLiteral("postgres"),
            QStringLiteral("defaultdb"),
            QStringLiteral("yugabyte"),
            QStringLiteral("highgo"),
            QStringLiteral("uxdb")
        }.contains(lower);
    }
    if (kind == DatabaseKind::SQLServer) {
        return QStringList{
            QStringLiteral("master"),
            QStringLiteral("tempdb"),
            QStringLiteral("model"),
            QStringLiteral("msdb")
        }.contains(lower);
    }
    if (kind == DatabaseKind::ClickHouse) {
        return QStringList{
            QStringLiteral("system"),
            QStringLiteral("information_schema"),
            QStringLiteral("default")
        }.contains(lower);
    }
    if (kind == DatabaseKind::Snowflake) {
        return QStringList{
            QStringLiteral("snowflake"),
            QStringLiteral("snowflake_sample_data")
        }.contains(lower);
    }
    return false;
}

bool isProtectedSchemaName(DatabaseKind kind, const QString &name) {
    const QString lower = name.toLower();
    if (protectedSchema(kind, name))
        return true;
    if (lower == QLatin1String("information_schema") ||
        lower == QLatin1String("sys") ||
        lower == QLatin1String("pg_catalog") ||
        lower.startsWith(QLatin1String("pg_toast")) ||
        lower.startsWith(QLatin1String("pg_temp"))) {
        return true;
    }
    if (isPgFamily(kind) && lower == QLatin1String("public"))
        return true;
    if (kind == DatabaseKind::SQLServer &&
        (lower == QLatin1String("dbo") || lower == QLatin1String("guest") ||
         lower == QLatin1String("db_owner") || lower == QLatin1String("db_accessadmin"))) {
        return true;
    }
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::YashanDb) {
        return QStringList{
            QStringLiteral("sys"), QStringLiteral("system"), QStringLiteral("sysaux"),
            QStringLiteral("sysdba"), QStringLiteral("ctxsys"), QStringLiteral("mdsys"),
            QStringLiteral("xdb"), QStringLiteral("outln"), QStringLiteral("dbsnmp"),
            QStringLiteral("ordsys"), QStringLiteral("wm_concat"), QStringLiteral("audsys")
        }.contains(lower);
    }
    if (kind == DatabaseKind::Db2) {
        return lower.startsWith(QLatin1String("sys")) ||
               lower == QLatin1String("sqlj") ||
               lower == QLatin1String("nullid");
    }
    if (kind == DatabaseKind::DuckDb && lower == QLatin1String("main"))
        return true;
    return false;
}

namespace {

void reportTaskProgress(const TaskContext &task,
                        const QString &phase,
                        int done,
                        int total,
                        int percentOverride = -1) {
    if (!task.report)
        return;
    TaskProgress p;
    p.phase = phase;
    p.done = done;
    p.total = total;
    p.unit = TaskUnit::Items;
    p.percentOverride = percentOverride;
    task.report(p);
}

QString queryPgDatabaseOid(Database &db, DatabaseKind kind, const QString &dbName, const Cancellation &cancel) {
    const QString sql = QStringLiteral("SELECT oid::text FROM pg_database WHERE datname = %1 AND NOT datistemplate")
                            .arg(escapeLiteral(dbName));
    const auto res = db.execute(sql, {2, 8192, 1024}, cancel);
    Q_UNUSED(kind);
    if (res.error.isEmpty() && !res.rows.isEmpty())
        return res.rows.front().value(0).toString();
    return {};
}

qint64 queryTableRowCount(Database &db,
                          DatabaseKind kind,
                          const QString &scopeName,
                          const QString &tableName,
                          bool isSchemaScope,
                          const Cancellation &cancel) {
    QString qualified;
    if (scopeName.isEmpty()) {
        qualified = quoteIdent(tableName, kind);
    } else if (isSchemaScope && isPgFamily(kind)) {
        qualified = quoteIdent(scopeName, kind) + QLatin1Char('.') + quoteIdent(tableName, kind);
    } else {
        qualified = quoteIdent(scopeName, kind) + QLatin1Char('.') + quoteIdent(tableName, kind);
    }
    const auto res = db.execute(QStringLiteral("SELECT COUNT(*) FROM %1").arg(qualified),
                                {2, 8192, 1024}, cancel);
    if (!res.error.isEmpty() || res.rows.isEmpty())
        return -1;
    bool ok = false;
    const qint64 cnt = res.rows.front().value(0).toLongLong(&ok);
    return ok ? cnt : -1;
}

NamespaceRenameReport executeNativeDdlRename(const NamespaceRenameRequest &request,
                                             const TaskContext &task) {
    NamespaceRenameReport report;
    report.strategyUsed = NamespaceRenameStrategy::NativeDdl;
    report.oldName = request.oldName.trimmed();
    report.newName = request.newName.trimmed();

    const auto preview = buildNativeNamespaceRenameSql(
        request.profile.driver, request.kind, report.oldName, report.newName, request.terminateSessions);
    if (!preview.supported) {
        recordStep(report, trText("原生 DDL"), report.oldName, false, false, 0, preview.error);
        return report;
    }

    reportTaskProgress(task, trText("连接管理库"), 0, int(preview.statements.size()), 15);
    const auto admin = adminProfileForNamespace(request.profile, request.kind, report.oldName);
    std::unique_ptr<Database> db;
    try {
        db = connectDatabase(admin);
    } catch (const std::exception &e) {
        recordStep(report, trText("连接"), report.oldName, false, false, 0, QString::fromUtf8(e.what()));
        return report;
    }

    const bool isSqlServerDb = (request.profile.driver == DatabaseKind::SQLServer &&
                                request.kind == NamespaceKind::Database);
    const bool isPgDb = (isPgFamily(request.profile.driver) &&
                         request.kind == NamespaceKind::Database);
    bool switchedSingleUser = false;

    for (int i = 0; i < int(preview.statements.size()); ++i) {
        if (task.cancel && task.cancel->load()) {
            report.cancelled = true;
            break;
        }
        const QString stmt = preview.statements[i];
        reportTaskProgress(task, trText("执行原生 DDL"), i, int(preview.statements.size()),
                           25 + (i * 65) / std::max(1, int(preview.statements.size())));
        auto res = db->execute(stmt, renameMetaLimits(), task.cancel);

        // PG active-session retry backoff when terminateSessions is enabled.
        if (isPgDb && request.terminateSessions && !res.error.isEmpty() && !res.cancelled &&
            stmt.contains(QLatin1String("ALTER DATABASE"), Qt::CaseInsensitive)) {
            const QString termSql = QStringLiteral(
                "SELECT pg_terminate_backend(pid) FROM pg_stat_activity "
                "WHERE datname = %1 AND pid <> pg_backend_pid();").arg(escapeLiteral(report.oldName));
            for (int attempt = 0; attempt < 3; ++attempt) {
                const QString lowerErr = res.error.toLower();
                if (!lowerErr.contains(QLatin1String("55006")) &&
                    !lowerErr.contains(QLatin1String("being accessed by other users")))
                    break;
                if (task.cancel && task.cancel->load()) {
                    report.cancelled = true;
                    break;
                }
                QThread::msleep(static_cast<unsigned long>(200 * (attempt + 1)));
                db->execute(termSql, renameMetaLimits(), task.cancel);
                res = db->execute(stmt, renameMetaLimits(), task.cancel);
                if (res.error.isEmpty() || res.cancelled)
                    break;
            }
        }

        if (res.cancelled || report.cancelled) {
            report.cancelled = true;
            break;
        }
        if (!res.error.isEmpty()) {
            // For pg_terminate_backend, treat permission/no-session errors as warning and continue
            if (stmt.contains(QLatin1String("pg_terminate_backend"), Qt::CaseInsensitive)) {
                recordStep(report, trText("断开会话"), report.oldName, true, true, 0,
                           trText("部分会话终止提示：%1").arg(res.error), stmt);
                continue;
            }
            recordStep(report, trText("原生 DDL"), report.newName, false, false, 0, res.error, stmt);
            break;
        }
        if (isSqlServerDb && stmt.contains(QLatin1String("SINGLE_USER"), Qt::CaseInsensitive))
            switchedSingleUser = true;
        if (isSqlServerDb && stmt.contains(QLatin1String("MULTI_USER"), Qt::CaseInsensitive))
            switchedSingleUser = false;
        recordStep(report, trText("原生 DDL"), report.newName, true, false, 0, trText("执行成功"), stmt);
    }

    // ALWAYS restore SQL Server MULTI_USER if we switched to SINGLE_USER and an error/cancel happened!
    if (isSqlServerDb && switchedSingleUser) {
        const QString targetName = (report.failedSteps == 0 && !report.cancelled) ? report.newName : report.oldName;
        const QString restoreSql = QStringLiteral("ALTER DATABASE %1 SET MULTI_USER;")
                                       .arg(quoteIdent(targetName, DatabaseKind::SQLServer));
        const auto restoreRes = db->execute(restoreSql, renameMetaLimits(), nullptr);
        if (!restoreRes.error.isEmpty()) {
            const QString altName = (targetName == report.newName) ? report.oldName : report.newName;
            const QString altSql = QStringLiteral("ALTER DATABASE %1 SET MULTI_USER;")
                                       .arg(quoteIdent(altName, DatabaseKind::SQLServer));
            db->execute(altSql, renameMetaLimits(), nullptr);
            recordStep(report, trText("恢复多用户模式"), targetName, false, true, 0, restoreRes.error, restoreSql);
        } else {
            recordStep(report, trText("恢复多用户模式"), targetName, true, false, 0,
                       trText("已恢复 MULTI_USER 模式"), restoreSql);
        }
    }

    if (report.failedSteps == 0 && !report.cancelled) {
        report.rollbackSqls.append(preview.rollbackHints);
        if (request.kind == NamespaceKind::Database && request.updateProfileReference &&
            request.profile.database.compare(report.oldName, Qt::CaseInsensitive) == 0) {
            report.updatedProfileDatabase = report.newName;
        }
        report.objectsMigrated = 1;
    }

    reportTaskProgress(task, trText("完成"), int(preview.statements.size()), int(preview.statements.size()), 100);
    return report;
}

NamespaceRenameReport executeLocalFileRename(const NamespaceRenameRequest &request,
                                             const TaskContext &task) {
    NamespaceRenameReport report;
    report.strategyUsed = NamespaceRenameStrategy::LocalFileRename;
    report.oldName = request.oldName.trimmed();
    report.newName = request.newName.trimmed();

    const QFileInfo oldInfo(report.oldName);
    const QFileInfo newInfo(report.newName);
    if (!oldInfo.exists() || !oldInfo.isFile()) {
        recordStep(report, trText("预检"), report.oldName, false, false, 0,
                   trText("源数据库文件不存在：%1").arg(report.oldName));
        return report;
    }
    if (newInfo.exists()) {
        recordStep(report, trText("预检"), report.newName, false, false, 0,
                   trText("目标文件已存在，为防覆盖已中止：%1").arg(report.newName));
        return report;
    }
    if (!newInfo.dir().exists()) {
        recordStep(report, trText("预检"), report.newName, false, false, 0,
                   trText("目标目录不存在：%1").arg(newInfo.absolutePath()));
        return report;
    }
    if (task.cancel && task.cancel->load()) {
        report.cancelled = true;
        return report;
    }

    // Flush WAL before renaming local database files so no uncommitted frames are lost or locked.
    if (request.profile.driver == DatabaseKind::SQLite) {
        sqlite3 *raw = nullptr;
        const QByteArray encoded = QFile::encodeName(report.oldName);
        if (sqlite3_open_v2(encoded.constData(), &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK && raw) {
            sqlite3_busy_timeout(raw, 1500);
            int logFrames = 0;
            int ckptFrames = 0;
            const int rc = sqlite3_wal_checkpoint_v2(raw, "main", SQLITE_CHECKPOINT_TRUNCATE, &logFrames, &ckptFrames);
            const QString errMsg = (rc != SQLITE_OK) ? QString::fromUtf8(sqlite3_errmsg(raw)) : QString();
            sqlite3_close(raw);
            if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) {
                recordStep(report, trText("WAL 检查点"), report.oldName, false, false, 0,
                           trText("文件被其他进程占用，无法完成 WAL 检查点刷盘：%1").arg(errMsg));
                return report;
            }
            if (rc == SQLITE_OK) {
                recordStep(report, trText("WAL 检查点"), report.oldName, true, false, ckptFrames,
                           trText("已完成检查点刷盘"));
            } else {
                recordStep(report, trText("WAL 检查点"), report.oldName, true, true, 0,
                           trText("检查点提示：%1").arg(errMsg));
            }
        } else if (raw) {
            const QString errMsg = QString::fromUtf8(sqlite3_errmsg(raw));
            sqlite3_close(raw);
            recordStep(report, trText("WAL 检查点"), report.oldName, true, true, 0,
                       trText("检查点提示：%1").arg(errMsg));
        }
    } else if (request.profile.driver == DatabaseKind::DuckDb) {
        try {
            auto duckDb = connectDatabase(request.profile);
            const auto ckpt = duckDb->execute(QStringLiteral("CHECKPOINT;"), renameMetaLimits(), task.cancel);
            if (ckpt.error.isEmpty()) {
                recordStep(report, trText("检查点"), report.oldName, true, false, 0, trText("已完成检查点刷盘"));
            } else {
                recordStep(report, trText("检查点"), report.oldName, true, true, 0,
                           trText("检查点提示：%1").arg(ckpt.error));
            }
        } catch (const std::exception &e) {
            recordStep(report, trText("检查点"), report.oldName, true, true, 0,
                       trText("检查点提示：%1").arg(QString::fromUtf8(e.what())));
        }
    }

    QVector<QPair<QString, QString>> moves;
    moves.push_back({report.oldName, report.newName});
    const QStringList suffixes = QStringList{
        QStringLiteral("-wal"),
        QStringLiteral("-shm"),
        QStringLiteral("-journal"),
        QStringLiteral(".wal"),
        QStringLiteral(".shm")
    };
    for (const QString &suffix : suffixes) {
        const QString srcSidecar = report.oldName + suffix;
        const QString dstSidecar = report.newName + suffix;
        if (QFileInfo::exists(srcSidecar)) {
            if (QFileInfo::exists(dstSidecar)) {
                recordStep(report, trText("预检"), dstSidecar, false, false, 0,
                           trText("目标伴生文件已存在：%1").arg(dstSidecar));
                return report;
            }
            moves.push_back({srcSidecar, dstSidecar});
        }
    }

    reportTaskProgress(task, trText("重命名本地文件"), 0, int(moves.size()), 30);
    QVector<QPair<QString, QString>> completed;
    for (int i = 0; i < int(moves.size()); ++i) {
        const auto &mv = moves[i];
        if (!QFile::rename(mv.first, mv.second)) {
            const QString err = trText("文件重命名失败：%1 → %2").arg(mv.first, mv.second);
            recordStep(report, trText("文件重命名"), mv.second, false, false, 0, err);
            // Roll back already-renamed files in reverse order.
            for (int r = int(completed.size()) - 1; r >= 0; --r) {
                QFile::rename(completed[r].second, completed[r].first);
            }
            recordStep(report, trText("回滚"), report.oldName, true, true, 0,
                       trText("已尝试回滚 %1 个已重命名文件。").arg(completed.size()));
            return report;
        }
        completed.push_back(mv);
        recordStep(report, trText("文件重命名"), QFileInfo(mv.second).fileName(), true, false, 0,
                   trText("已移动到 %1").arg(mv.second));
    }

    report.objectsMigrated = int(completed.size());
    report.updatedProfileDatabase = report.newName;
    reportTaskProgress(task, trText("完成"), int(moves.size()), int(moves.size()), 100);
    return report;
}

NamespaceRenameReport executeCloneVerifyDropRename(const NamespaceRenameRequest &request,
                                                   const TaskContext &task) {
    NamespaceRenameReport report;
    report.strategyUsed = NamespaceRenameStrategy::CloneVerifyDrop;
    report.oldName = request.oldName.trimmed();
    report.newName = request.newName.trimmed();

    const bool isSchema = (request.kind == NamespaceKind::Schema);

    // Optional Oracle / OceanBaseOracle / Dameng target user-schema creation before cloning.
    if (isSchema && !request.targetUserPassword.isEmpty() &&
        (usesOracleSql(request.profile.driver) || request.profile.driver == DatabaseKind::Dameng)) {
        NamespaceDraft draft;
        draft.kind = NamespaceKind::Schema;
        draft.name = report.newName;
        draft.password = request.targetUserPassword;
        draft.defaultTablespace = request.targetDefaultTablespace;
        draft.grantSession = true;
        const auto createRes = createNamespace(request.profile, draft, task.cancel);
        if (createRes.cancelled) {
            report.cancelled = true;
            return report;
        }
        if (!createRes.applied) {
            recordStep(report, trText("创建目标用户"), report.newName, false, false, 0,
                       redactSecret(createRes.error, request.targetUserPassword));
            return report;
        }
        recordStep(report, trText("创建目标用户"), report.newName, true, false, 0,
                   trText("已创建目标用户 / Schema"));
    }

    DatabaseCloneRequest cloneReq;
    cloneReq.source = request.profile;
    cloneReq.target = request.profile;
    if (cloneReq.source.id.isEmpty()) {
        cloneReq.source.id = QStringLiteral("__quesail_ns_rename__");
        cloneReq.target.id = cloneReq.source.id;
    }
    cloneReq.isSchemaScope = isSchema;
    if (isSchema) {
        cloneReq.sourceDatabase = request.profile.database;
        cloneReq.targetDatabase = request.profile.database;
        cloneReq.sourceSchema = report.oldName;
        cloneReq.targetSchema = report.newName;
    } else {
        cloneReq.sourceDatabase = report.oldName;
        cloneReq.targetDatabase = report.newName;
    }
    cloneReq.mode = DatabaseCloneMode::SchemaAndData;
    cloneReq.conflictPolicy = DatabaseCloneConflictPolicy::Abort;
    cloneReq.options.stripDefiner = request.stripDefiner;
    cloneReq.options.continueOnError = false;

    const auto cloneReport = executeDatabaseClone(cloneReq, task);
    report.cancelled = cloneReport.cancelled;
    report.tablesVerified = cloneReport.tablesCopied;
    report.objectsMigrated = cloneReport.objectsSucceeded;

    for (const auto &item : cloneReport.items) {
        recordStep(report,
                   databaseCloneObjectKindLabel(item.kind),
                   item.name,
                   item.status != DatabaseCloneItemStatus::Failed,
                   item.status == DatabaseCloneItemStatus::Warning,
                   item.rowsCopied,
                   item.message,
                   item.failedSql);
    }

    if (report.cancelled || !cloneReport.succeeded || cloneReport.objectsFailed > 0) {
        if (supportsNamespaceDrop(request.profile.driver, request.kind)) {
            try {
                report.rollbackSqls.push_back(
                    dropNamespaceSql(request.profile, request.kind, report.newName, true));
            } catch (const std::exception &) {
            }
        } else if (request.kind == NamespaceKind::Database &&
                   isLocalFileDatabase(request.profile.driver)) {
            report.rollbackSqls.push_back(
                QStringLiteral("-- %1: %2").arg(trText("清理原库"), report.newName));
        }
        return report;
    }

    // Extra row-count parity verification for SQL engines where we can connect directly.
    bool verifyOk = true;
    if (request.profile.driver != DatabaseKind::SQLite) {
        try {
            auto srcProfile = request.profile;
            auto dstProfile = request.profile;
            if (!isSchema) {
                srcProfile.database = report.oldName;
                dstProfile.database = report.newName;
            }
            const auto tables = listCloneableSourceTables(
                request.profile,
                isSchema ? request.profile.database : report.oldName,
                isSchema ? report.oldName : QString(),
                isSchema,
                task.cancel,
                nullptr);
            const auto targetTables = listCloneableSourceTables(
                request.profile,
                isSchema ? request.profile.database : report.newName,
                isSchema ? report.newName : QString(),
                isSchema,
                task.cancel,
                nullptr);
            if (!tables.isEmpty() && !targetTables.isEmpty()) {
                QSet<QString> targetSet;
                for (const QString &t : targetTables)
                    targetSet.insert(t.toLower());
                QStringList missing;
                for (const QString &t : tables) {
                    if (!targetSet.contains(t.toLower()))
                        missing.push_back(t);
                }
                if (!missing.isEmpty() || targetTables.size() != tables.size()) {
                    verifyOk = false;
                    recordStep(report, trText("表数量校验"), report.newName, false, false,
                               int(targetTables.size()),
                               trText("源表 %1 张与目标表 %2 张不一致，已阻止删除原命名空间。")
                                   .arg(tables.size())
                                   .arg(targetTables.size()));
                } else {
                    recordStep(report, trText("表数量校验"), report.newName, true, false,
                               int(targetTables.size()),
                               trText("表数量一致（%1 张）").arg(targetTables.size()));
                }
            }
            if (!tables.isEmpty()) {
                auto srcDb = connectDatabase(srcProfile);
                auto dstDb = connectDatabase(dstProfile);
                const DatabaseKind k = request.profile.driver;
                auto findSinglePkColumn = [&](Database &conn, const QString &scope, const QString &tbl) -> QString {
                    QString q;
                    if (isMySqlFamily(k)) {
                        q = QStringLiteral("SELECT COLUMN_NAME FROM information_schema.KEY_COLUMN_USAGE "
                                           "WHERE TABLE_SCHEMA = %1 AND TABLE_NAME = %2 AND CONSTRAINT_NAME = 'PRIMARY'")
                                .arg(escapeLiteral(scope), escapeLiteral(tbl));
                    } else if (isPgFamily(k) && isSchema) {
                        q = QStringLiteral("SELECT a.attname FROM pg_index i "
                                           "JOIN pg_attribute a ON a.attrelid = i.indrelid AND a.attnum = ANY(i.indkey) "
                                           "JOIN pg_class c ON c.oid = i.indrelid "
                                           "JOIN pg_namespace n ON n.oid = c.relnamespace "
                                           "WHERE i.indisprimary AND n.nspname = %1 AND c.relname = %2")
                                .arg(escapeLiteral(scope), escapeLiteral(tbl));
                    } else if (k == DatabaseKind::SQLServer && isSchema) {
                        q = QStringLiteral("SELECT c.name FROM sys.indexes i "
                                           "JOIN sys.index_columns ic ON i.object_id = ic.object_id AND i.index_id = ic.index_id "
                                           "JOIN sys.columns c ON ic.object_id = c.object_id AND ic.column_id = c.column_id "
                                           "JOIN sys.tables t ON i.object_id = t.object_id "
                                           "JOIN sys.schemas s ON t.schema_id = s.schema_id "
                                           "WHERE i.is_primary_key = 1 AND s.name = %1 AND t.name = %2")
                                .arg(escapeLiteral(scope), escapeLiteral(tbl));
                    } else {
                        return {};
                    }
                    const auto r = conn.execute(q, {4, 4096, 1024}, task.cancel);
                    if (r.error.isEmpty() && r.rows.size() == 1)
                        return r.rows.front().value(0).toString();
                    return {};
                };

                auto queryTableStats = [&](Database &conn, const QString &scope, const QString &tbl, const QString &pkCol) -> QStringList {
                    const QString qual = scope.isEmpty()
                        ? quoteIdent(tbl, k)
                        : quoteIdent(scope, k) + QLatin1Char('.') + quoteIdent(tbl, k);
                    if (!pkCol.isEmpty()) {
                        const QString qPk = quoteIdent(pkCol, k);
                        const auto r = conn.execute(
                            QStringLiteral("SELECT COUNT(*), MIN(%1), MAX(%1) FROM %2").arg(qPk, qual),
                            {2, 8192, 1024}, task.cancel);
                        if (r.error.isEmpty() && !r.rows.isEmpty() && r.rows.front().size() >= 3) {
                            return QStringList{
                                r.rows.front().value(0).toString(),
                                r.rows.front().value(1).toString(),
                                r.rows.front().value(2).toString()
                            };
                        }
                    }
                    const qint64 cnt = queryTableRowCount(conn, k, scope, tbl, isSchema, task.cancel);
                    return cnt >= 0 ? QStringList{QString::number(cnt)} : QStringList{};
                };

                const int totalTbls = int(tables.size());
                for (int i = 0; i < totalTbls; ++i) {
                    if (task.cancel && task.cancel->load()) {
                        report.cancelled = true;
                        verifyOk = false;
                        break;
                    }
                    const QString &tbl = tables[i];
                    reportTaskProgress(task, trText("校验数据表：%1 (%2/%3)").arg(tbl).arg(i + 1).arg(totalTbls),
                                       i, totalTbls, 75 + (i * 20) / std::max(1, totalTbls));
                    const QString srcScope = isSchema ? report.oldName : QString();
                    const QString dstScope = isSchema ? report.newName : QString();
                    const QString pkCol = findSinglePkColumn(*srcDb, report.oldName, tbl);
                    const QStringList srcStats = queryTableStats(*srcDb, srcScope, tbl, pkCol);
                    const QStringList dstStats = queryTableStats(*dstDb, dstScope, tbl, pkCol);
                    if (!srcStats.isEmpty() && !dstStats.isEmpty() && srcStats.size() == dstStats.size()) {
                        const qint64 dstCnt = dstStats[0].toLongLong();
                        if (srcStats[0] != dstStats[0]) {
                            verifyOk = false;
                            recordStep(report, trText("行数校验"), tbl, false, false, dstCnt,
                                       trText("源表 %1 行与目标表 %2 行不一致，已阻止删除原命名空间。")
                                           .arg(srcStats[0], dstStats[0]));
                        } else if (srcStats.size() == 3 && (srcStats[1] != dstStats[1] || srcStats[2] != dstStats[2])) {
                            verifyOk = false;
                            recordStep(report, trText("主键边界校验"), tbl, false, false, dstCnt,
                                       trText("行数相同但主键边界不一致（源 %1..%2 vs 目标 %3..%4）。")
                                           .arg(srcStats[1], srcStats[2], dstStats[1], dstStats[2]));
                        } else {
                            recordStep(report, trText("行数校验"), tbl, true, false, dstCnt,
                                       srcStats.size() == 3
                                           ? trText("校验一致（%1 行，主键 %2..%3）").arg(dstStats[0], dstStats[1], dstStats[2])
                                           : trText("校验一致（%1 行）").arg(dstCnt));
                        }
                    }
                }

                // View count parity check
                QString viewCountSql;
                if (isMySqlFamily(k))
                    viewCountSql = QStringLiteral("SELECT COUNT(*) FROM information_schema.VIEWS WHERE TABLE_SCHEMA = %1");
                else if (isPgFamily(k) && isSchema)
                    viewCountSql = QStringLiteral("SELECT COUNT(*) FROM information_schema.views WHERE table_schema = %1");
                else if (k == DatabaseKind::SQLServer && isSchema)
                    viewCountSql = QStringLiteral("SELECT COUNT(*) FROM sys.views v JOIN sys.schemas s ON v.schema_id = s.schema_id WHERE s.name = %1");
                if (!viewCountSql.isEmpty()) {
                    const auto sv = srcDb->execute(viewCountSql.arg(escapeLiteral(report.oldName)), {2, 4096, 512}, task.cancel);
                    const auto dv = dstDb->execute(viewCountSql.arg(escapeLiteral(report.newName)), {2, 4096, 512}, task.cancel);
                    if (sv.error.isEmpty() && dv.error.isEmpty() && !sv.rows.isEmpty() && !dv.rows.isEmpty()) {
                        const int sc = sv.rows.front().value(0).toInt();
                        const int dc = dv.rows.front().value(0).toInt();
                        recordStep(report, trText("视图数量校验"), report.newName, sc == dc, sc != dc, dc,
                                   sc == dc ? trText("视图数量一致（%1）").arg(dc)
                                            : trText("源视图 %1 个与目标视图 %2 个不一致。").arg(sc).arg(dc));
                    }
                }

                // PostgreSQL sequence last_value parity check
                if (isPgFamily(k) && isSchema && !report.cancelled) {
                    const auto seqRes = srcDb->execute(
                        QStringLiteral("SELECT sequencename, last_value FROM pg_sequences WHERE schemaname = %1")
                            .arg(escapeLiteral(report.oldName)), {256, 32768, 4096}, task.cancel);
                    if (seqRes.error.isEmpty()) {
                        for (const auto &row : seqRes.rows) {
                            const QString seqName = row.value(0).toString();
                            const QString srcVal = row.value(1).toString();
                            const auto dSeq = dstDb->execute(
                                QStringLiteral("SELECT last_value FROM pg_sequences WHERE schemaname = %1 AND sequencename = %2")
                                    .arg(escapeLiteral(report.newName), escapeLiteral(seqName)), {2, 4096, 512}, task.cancel);
                            if (dSeq.error.isEmpty() && !dSeq.rows.isEmpty()) {
                                const QString dstVal = dSeq.rows.front().value(0).toString();
                                if (srcVal != dstVal) {
                                    recordStep(report, trText("序列校验"), seqName, true, true, 0,
                                               trText("序列当前值不一致（源 %1 vs 目标 %2），建议切换前核对。").arg(srcVal, dstVal));
                                } else {
                                    recordStep(report, trText("序列校验"), seqName, true, false, dstVal.toLongLong(),
                                               trText("序列值一致（%1）").arg(dstVal));
                                }
                            }
                        }
                    }
                }
            }
        } catch (const std::exception &e) {
            recordStep(report, trText("行数校验"), report.newName, true, true, 0,
                       trText("附加行数校验未完成：%1").arg(QString::fromUtf8(e.what())));
        }
    }

    if (request.migrateGrants && isMySqlFamily(request.profile.driver) && !isSchema && !report.cancelled) {
        try {
            auto adminDb = connectDatabase(adminProfileForNamespace(request.profile, request.kind, report.oldName));
            const QStringList grants = collectMysqlDatabaseGrants(*adminDb, report.oldName, report.newName, task.cancel);
            for (const QString &g : grants) {
                const auto r = adminDb->execute(g, renameMetaLimits(), task.cancel);
                if (r.error.isEmpty()) {
                    ++report.grantsApplied;
                    recordStep(report, trText("权限迁移"), report.newName, true, false, 0, trText("已授权"), g);
                } else {
                    recordStep(report, trText("权限迁移"), report.newName, true, true, 0, r.error, g);
                }
            }
        } catch (const std::exception &e) {
            recordStep(report, trText("权限迁移"), report.newName, true, true, 0, QString::fromUtf8(e.what()));
        }
    }

    // Drop old namespace ONLY when user explicitly opted in AND 100% verified.
    if (request.dropOldAfterVerify && verifyOk && report.failedSteps == 0 && !report.cancelled) {
        if (request.profile.driver == DatabaseKind::SQLite && !isSchema) {
            if (QFile::remove(report.oldName)) {
                report.oldNamespaceDropped = true;
                recordStep(report, trText("清理原库"), report.oldName, true, false, 0, trText("已删除原 SQLite 文件"));
            } else {
                recordStep(report, trText("清理原库"), report.oldName, true, true, 0, trText("无法删除原 SQLite 文件"));
            }
        } else {
            bool blockDamengUserDrop = false;
            if (request.profile.driver == DatabaseKind::Dameng && isSchema) {
                try {
                    auto adminDb = connectDatabase(adminProfileForNamespace(request.profile, request.kind, report.oldName));
                    const auto ownerRes = adminDb->execute(
                        QStringLiteral("SELECT USERNAME FROM SYS.ALL_USERS WHERE USERNAME = %1")
                            .arg(escapeLiteral(report.oldName)), renameMetaLimits(), task.cancel);
                    if (ownerRes.error.isEmpty() && !ownerRes.rows.isEmpty()) {
                        blockDamengUserDrop = true;
                        recordStep(report, trText("安全保护"), report.oldName, true, true, 0,
                                   trText("该 Schema 与达梦用户同名，克隆后请勿勾选自动删除原 Schema。"));
                    }
                } catch (...) {
                }
            }
            if (!blockDamengUserDrop) {
                QString expectedId;
                if (isPgFamily(request.profile.driver) && !isSchema) {
                    try {
                        auto adminDb = connectDatabase(adminProfileForNamespace(request.profile, request.kind, report.oldName));
                        expectedId = queryPgDatabaseOid(*adminDb, request.profile.driver, report.oldName, task.cancel);
                    } catch (...) {
                    }
                }
                const auto dropRes = dropNamespace(request.profile, request.kind, report.oldName, task.cancel, true, expectedId);
                if (dropRes.applied) {
                    report.oldNamespaceDropped = true;
                    recordStep(report, trText("清理原命名空间"), report.oldName, true, false, 0,
                               trText("已安全删除原命名空间"));
                } else {
                    recordStep(report, trText("清理原命名空间"), report.oldName, true, true, 0,
                               trText("新命名空间已就绪，但原命名空间删除未完成：%1").arg(dropRes.error));
                }
            }
        }
    }

    if (report.failedSteps == 0 && !report.cancelled &&
        request.kind == NamespaceKind::Database && request.updateProfileReference &&
        request.profile.database.compare(report.oldName, Qt::CaseInsensitive) == 0) {
        report.updatedProfileDatabase = report.newName;
    }
    return report;
}

} // namespace

} // namespace quesail::ns_rename_internal

namespace quesail {

bool isProtectedNamespaceForRename(DatabaseKind kind,
                                   NamespaceKind nsKind,
                                   const QString &name) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QString lower = trimmed.toLower();
    if (nsKind == NamespaceKind::Database)
        return ns_rename_internal::isProtectedDbName(kind, lower);
    return ns_rename_internal::isProtectedSchemaName(kind, trimmed);
}

QVector<NamespaceRenameStrategy> supportedNamespaceRenameStrategies(
    DatabaseKind kind,
    NamespaceKind nsKind) {
    if (nsKind == NamespaceKind::Database) {
        if (ns_rename_internal::isPgFamily(kind))
            return {NamespaceRenameStrategy::NativeDdl};
        if (kind == DatabaseKind::SQLServer)
            return {NamespaceRenameStrategy::NativeDdl};
        if (isAnalyticalMySql(kind))
            return {NamespaceRenameStrategy::NativeDdl};
        if (kind == DatabaseKind::Snowflake || kind == DatabaseKind::ClickHouse)
            return {NamespaceRenameStrategy::NativeDdl};
        if (ns_rename_internal::isLocalFileDatabase(kind))
            return {NamespaceRenameStrategy::LocalFileRename, NamespaceRenameStrategy::CloneVerifyDrop};
        if (isMySqlFamily(kind))
            return {NamespaceRenameStrategy::MysqlFastMove, NamespaceRenameStrategy::CloneVerifyDrop};
        return {};
    }

    // Schema
    if (ns_rename_internal::isPgFamily(kind) ||
        kind == DatabaseKind::Snowflake ||
        isH2Family(kind) ||
        kind == DatabaseKind::HsqlDb ||
        isTrinoFamily(kind)) {
        return {NamespaceRenameStrategy::NativeDdl};
    }
    if (kind == DatabaseKind::SQLServer)
        return {NamespaceRenameStrategy::SqlServerSchemaTransfer, NamespaceRenameStrategy::CloneVerifyDrop};
    if (usesOracleSql(kind) ||
        kind == DatabaseKind::Dameng ||
        kind == DatabaseKind::YashanDb ||
        kind == DatabaseKind::Db2 ||
        kind == DatabaseKind::DuckDb) {
        return {NamespaceRenameStrategy::CloneVerifyDrop};
    }
    return {};
}

bool supportsNamespaceRename(DatabaseKind kind, NamespaceKind nsKind) {
    return !supportedNamespaceRenameStrategies(kind, nsKind).isEmpty();
}

QString namespaceRenameStrategyLabel(NamespaceRenameStrategy strategy) {
    switch (strategy) {
    case NamespaceRenameStrategy::NativeDdl:
        return trText("原生 DDL");
    case NamespaceRenameStrategy::LocalFileRename:
        return trText("本地文件重命名");
    case NamespaceRenameStrategy::MysqlFastMove:
        return trText("MySQL 原子移表");
    case NamespaceRenameStrategy::SqlServerSchemaTransfer:
        return trText("SQL Server 对象转移");
    case NamespaceRenameStrategy::CloneVerifyDrop:
        return trText("克隆校验后切换");
    case NamespaceRenameStrategy::Unsupported:
        break;
    }
    return trText("不支持");
}

QString namespaceRenameStrategyDescription(NamespaceRenameStrategy strategy) {
    switch (strategy) {
    case NamespaceRenameStrategy::NativeDdl:
        return trText("直接执行数据库原生 RENAME 语句，瞬时完成且无数据拷贝。");
    case NamespaceRenameStrategy::LocalFileRename:
        return trText("原子重命名本地主库文件及其 WAL/SHM/Journal 伴生文件，失败自动回滚。");
    case NamespaceRenameStrategy::MysqlFastMove:
        return trText("创建新库后用单条 RENAME TABLE 零拷贝移表，并按词法重写视图、触发器、例程与事件引用。");
    case NamespaceRenameStrategy::SqlServerSchemaTransfer:
        return trText("创建新 Schema 后逐对象执行 ALTER SCHEMA TRANSFER 零拷贝转移，并可选重写模块引用。");
    case NamespaceRenameStrategy::CloneVerifyDrop:
        return trText("完整克隆结构与数据至新命名空间，逐表核验行数后再决定是否清理旧命名空间。");
    case NamespaceRenameStrategy::Unsupported:
        break;
    }
    return trText("当前数据库类型不支持命名空间重命名。");
}

NamespaceRenameSqlPreview buildNativeNamespaceRenameSql(
    DatabaseKind kind,
    NamespaceKind nsKind,
    const QString &oldName,
    const QString &newName,
    bool terminateSessions) {
    NamespaceRenameSqlPreview preview;
    const QString validation = ns_rename_internal::validateTargetNamespaceName(kind, nsKind, oldName, newName);
    if (!validation.isEmpty()) {
        preview.error = validation;
        return preview;
    }

    const QString oldT = oldName.trimmed();
    const QString newT = newName.trimmed();
    const QString qOld = ns_rename_internal::quoteIdent(oldT, kind);
    const QString qNew = ns_rename_internal::quoteIdent(newT, kind);

    if (nsKind == NamespaceKind::Schema) {
        if (ns_rename_internal::isPgFamily(kind)) {
            preview.supported = true;
            preview.statements.push_back(QStringLiteral("ALTER SCHEMA %1 RENAME TO %2;").arg(qOld, qNew));
            preview.rollbackHints.push_back(QStringLiteral("ALTER SCHEMA %1 RENAME TO %2;").arg(qNew, qOld));
            return preview;
        }
        if (kind == DatabaseKind::Snowflake || isTrinoFamily(kind) ||
            isH2Family(kind) || kind == DatabaseKind::HsqlDb) {
            preview.supported = true;
            preview.statements.push_back(QStringLiteral("ALTER SCHEMA %1 RENAME TO %2;").arg(qOld, qNew));
            preview.rollbackHints.push_back(QStringLiteral("ALTER SCHEMA %1 RENAME TO %2;").arg(qNew, qOld));
            return preview;
        }
        preview.error = trText("当前数据库方言不支持原生 Schema 重命名 DDL。");
        return preview;
    }

    // Database
    if (ns_rename_internal::isPgFamily(kind)) {
        preview.supported = true;
        if (terminateSessions && kind != DatabaseKind::CockroachDb && kind != DatabaseKind::Redshift) {
            preview.statements.push_back(
                QStringLiteral("SELECT pg_terminate_backend(pid) FROM pg_stat_activity "
                               "WHERE datname = %1 AND pid <> pg_backend_pid();")
                    .arg(ns_rename_internal::escapeLiteral(oldT)));
        }
        preview.statements.push_back(QStringLiteral("ALTER DATABASE %1 RENAME TO %2;").arg(qOld, qNew));
        preview.rollbackHints.push_back(QStringLiteral("ALTER DATABASE %1 RENAME TO %2;").arg(qNew, qOld));
        preview.warning = trText("PostgreSQL 不允许重命名当前连接所在的数据库，执行时将自动切换至维护库。");
        return preview;
    }
    if (kind == DatabaseKind::SQLServer) {
        preview.supported = true;
        if (terminateSessions) {
            preview.statements.push_back(
                QStringLiteral("ALTER DATABASE %1 SET SINGLE_USER WITH ROLLBACK IMMEDIATE;").arg(qOld));
        }
        preview.statements.push_back(
            QStringLiteral("ALTER DATABASE %1 MODIFY NAME = %2;").arg(qOld, qNew));
        if (terminateSessions) {
            preview.statements.push_back(
                QStringLiteral("ALTER DATABASE %1 SET MULTI_USER;").arg(qNew));
        }
        preview.rollbackHints.push_back(
            QStringLiteral("ALTER DATABASE %1 MODIFY NAME = %2;").arg(qNew, qOld));
        return preview;
    }
    if (isAnalyticalMySql(kind)) {
        preview.supported = true;
        preview.statements.push_back(QStringLiteral("ALTER DATABASE %1 RENAME %2;").arg(qOld, qNew));
        preview.rollbackHints.push_back(QStringLiteral("ALTER DATABASE %1 RENAME %2;").arg(qNew, qOld));
        return preview;
    }
    if (kind == DatabaseKind::Snowflake) {
        preview.supported = true;
        preview.statements.push_back(QStringLiteral("ALTER DATABASE %1 RENAME TO %2;").arg(qOld, qNew));
        preview.rollbackHints.push_back(QStringLiteral("ALTER DATABASE %1 RENAME TO %2;").arg(qNew, qOld));
        return preview;
    }
    if (kind == DatabaseKind::ClickHouse) {
        preview.supported = true;
        preview.statements.push_back(QStringLiteral("RENAME DATABASE %1 TO %2;").arg(qOld, qNew));
        preview.rollbackHints.push_back(QStringLiteral("RENAME DATABASE %1 TO %2;").arg(qNew, qOld));
        preview.warning = trText("ClickHouse RENAME DATABASE 仅支持 Atomic 数据库引擎。");
        return preview;
    }
    preview.error = trText("当前数据库方言不支持原生数据库重命名 DDL。");
    return preview;
}

NamespaceRenameReport executeNamespaceRename(
    const NamespaceRenameRequest &request,
    const TaskContext &task) {
    QElapsedTimer timer;
    timer.start();

    const DatabaseKind kind = request.profile.driver;
    const auto strategies = supportedNamespaceRenameStrategies(kind, request.kind);
    NamespaceRenameReport report;
    report.oldName = request.oldName.trimmed();
    report.newName = request.newName.trimmed();

    if (request.profile.readOnly) {
        ns_rename_internal::recordStep(report, trText("预检"), report.oldName, false, false, 0,
                                       trText("只读连接不允许执行重命名操作。"));
        ns_rename_internal::finalizeRenameReport(report, timer.elapsed());
        return report;
    }

    if (strategies.isEmpty()) {
        ns_rename_internal::recordStep(report, trText("预检"), report.oldName, false, false, 0,
                                       trText("当前数据库类型不支持命名空间重命名。"));
        ns_rename_internal::finalizeRenameReport(report, timer.elapsed());
        return report;
    }

    const QString validation = ns_rename_internal::validateTargetNamespaceName(
        kind, request.kind, report.oldName, report.newName);
    if (!validation.isEmpty()) {
        ns_rename_internal::recordStep(report, trText("预检"), report.newName, false, false, 0, validation);
        ns_rename_internal::finalizeRenameReport(report, timer.elapsed());
        return report;
    }

    const NamespaceRenameStrategy chosen =
        strategies.contains(request.strategy) ? request.strategy : strategies.front();

    try {
        switch (chosen) {
        case NamespaceRenameStrategy::NativeDdl:
            report = ns_rename_internal::executeNativeDdlRename(request, task);
            break;
        case NamespaceRenameStrategy::LocalFileRename:
            report = ns_rename_internal::executeLocalFileRename(request, task);
            break;
        case NamespaceRenameStrategy::MysqlFastMove:
            report = ns_rename_internal::executeMysqlFastMoveRename(request, task);
            break;
        case NamespaceRenameStrategy::SqlServerSchemaTransfer:
            report = ns_rename_internal::executeSqlServerSchemaTransferRename(request, task);
            break;
        case NamespaceRenameStrategy::CloneVerifyDrop:
            report = ns_rename_internal::executeCloneVerifyDropRename(request, task);
            break;
        case NamespaceRenameStrategy::Unsupported:
            ns_rename_internal::recordStep(report, trText("预检"), report.oldName, false, false, 0,
                                           trText("当前数据库类型不支持命名空间重命名。"));
            break;
        }
    } catch (const std::exception &e) {
        const QString msg = ns_rename_internal::redactSecret(
            QString::fromUtf8(e.what()), request.targetUserPassword).trimmed();
        ns_rename_internal::recordStep(report, trText("执行"), report.oldName, false, false, 0,
                                       msg.isEmpty() ? trText("执行失败") : msg);
    } catch (...) {
        ns_rename_internal::recordStep(report, trText("执行"), report.oldName, false, false, 0,
                                       trText("执行失败"));
    }

    report.oldName = request.oldName.trimmed();
    report.newName = request.newName.trimmed();
    report.strategyUsed = chosen;
    ns_rename_internal::finalizeRenameReport(report, timer.elapsed());
    return report;
}

} // namespace quesail
