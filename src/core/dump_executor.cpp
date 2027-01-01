// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dump_executor.hpp"
#include "dump_partition_helpers.hpp"
#include "quesail/clickhouse_database_export.hpp"
#include "quesail/cockroach_schema_export.hpp"
#include "quesail/cql_schema_export.hpp"
#include "quesail/dameng_schema_export.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/db2_schema_export.hpp"
#include "quesail/dolt_database_export.hpp"
#include "quesail/duckdb_schema_export.hpp"
#include "quesail/firebird_schema_export.hpp"
#include "quesail/i18n.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/mysql_fast_dump.hpp"
#include "quesail/oracle_schema_export.hpp"
#include "quesail/pgwire_export.hpp"
#include "quesail/sqlite_ops.hpp"
#include "quesail/sqlserver_schema_export.hpp"
#include "quesail/table_design.hpp"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QThread>
#include <algorithm>
#include <mutex>
#include <thread>

#ifdef QUESAIL_DUMP_ZLIB
#include <zlib.h>
#endif

namespace quesail {
namespace {

sql::Dialect lexicalDialectFor(DatabaseKind kind) {
    if (kind == DatabaseKind::Dameng || kind == DatabaseKind::Oracle || kind == DatabaseKind::YashanDb)
        return sql::Dialect::Oracle;
    if (kind == DatabaseKind::SQLServer)
        return sql::Dialect::SQLServer;
    if (kind == DatabaseKind::SQLite)
        return sql::Dialect::SQLite;
    if (isMySqlFamily(kind))
        return sql::Dialect::MySQL;
    if (kind == DatabaseKind::Firebird)
        return sql::Dialect::Firebird;
    if (kind == DatabaseKind::ClickHouse)
        return sql::Dialect::ClickHouse;
    if (isCqlFamily(kind))
        return sql::Dialect::Cassandra;
    return sql::Dialect::PostgreSQL;
}

QString sanitizeFileStem(QString raw) {
    static const QRegularExpression kUnsafe(QStringLiteral(R"([<>:"/\\|?*\x00-\x1f\x7f])"));
    raw = raw.trimmed().replace(kUnsafe, QStringLiteral("_"));
    while (raw.startsWith(QLatin1Char('.')))
        raw.remove(0, 1);
    raw.truncate(64);
    if (raw.isEmpty())
        return QStringLiteral("target");
    return raw;
}

QStringList nonCommentUpperTokens(const QByteArray& stmtBytes, sql::Dialect dialect, int maxTokens = 16) {
    const std::string_view view(stmtBytes.constData(), std::size_t(stmtBytes.size()));
    const auto lexed = sql::lex(view, dialect);
    QStringList out;
    out.reserve(maxTokens);
    for (const auto& t : lexed.tokens) {
        if (t.kind == sql::TokenKind::Comment)
            continue;
        out << QString::fromUtf8(stmtBytes.constData() + t.begin, qsizetype(t.end - t.begin)).toUpper();
        if (out.size() >= maxTokens)
            break;
    }
    return out;
}

QString unquoteIdent(QString s) {
    s = s.trimmed();
    if (s.size() >= 2 && ((s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"'))) ||
                          (s.startsWith(QLatin1Char('`')) && s.endsWith(QLatin1Char('`'))) ||
                          (s.startsWith(QLatin1Char('[')) && s.endsWith(QLatin1Char(']'))))) {
        return s.mid(1, s.size() - 2);
    }
    return s;
}

QString extractTargetTableName(const QByteArray& stmtBytes, const QStringList& toks, sql::Dialect dialect) {
    const std::string_view view(stmtBytes.constData(), std::size_t(stmtBytes.size()));
    const auto lexed = sql::lex(view, dialect);
    QStringList raw;
    for (const auto& t : lexed.tokens) {
        if (t.kind == sql::TokenKind::Comment)
            continue;
        raw << QString::fromUtf8(stmtBytes.constData() + t.begin, qsizetype(t.end - t.begin));
        if (raw.size() >= 10)
            break;
    }
    int tableIdx = -1;
    if (toks.value(0) == QLatin1String("INSERT") && toks.value(1) == QLatin1String("INTO")) {
        tableIdx = 2;
    } else if (toks.value(0) == QLatin1String("CREATE")) {
        for (int i = 1; i < std::min<int>(int(toks.size()), 6); ++i) {
            if (toks[i] == QLatin1String("TABLE")) {
                tableIdx = i + 1;
                if (tableIdx + 2 < toks.size() && toks[tableIdx] == QLatin1String("IF") &&
                    toks[tableIdx + 1] == QLatin1String("NOT") && toks[tableIdx + 2] == QLatin1String("EXISTS")) {
                    tableIdx += 3;
                }
                break;
            }
        }
    } else if (toks.value(0) == QLatin1String("ALTER") && toks.value(1) == QLatin1String("TABLE")) {
        tableIdx = 2;
    }
    if (tableIdx < 0 || tableIdx >= raw.size())
        return {};
    QString name = unquoteIdent(raw[tableIdx]);
    if (tableIdx + 2 < raw.size() && raw[tableIdx + 1] == QLatin1String("."))
        name = unquoteIdent(raw[tableIdx + 2]);
    return name;
}

DumpStatementBucket classifyStatement(const QStringList& toks, sql::Dialect dialect) {
    if (toks.isEmpty())
        return DumpStatementBucket::Other;
    if (isPreTablePartitionDdl(toks, dialect))
        return DumpStatementBucket::PreTables;
    const QString& t0 = toks[0];
    if (t0 == QLatin1String("INSERT") || t0 == QLatin1String("COPY") ||
        t0 == QLatin1String("SET") || t0 == QLatin1String("COMMIT")) {
        if (t0 == QLatin1String("SET") && toks.value(1) == QLatin1String("IDENTITY_INSERT"))
            return DumpStatementBucket::Data;
        if (t0 == QLatin1String("INSERT") || t0 == QLatin1String("COPY") || t0 == QLatin1String("COMMIT"))
            return DumpStatementBucket::Data;
        return DumpStatementBucket::Other;
    }
    if (t0 == QLatin1String("GRANT") || t0 == QLatin1String("REVOKE"))
        return DumpStatementBucket::Grants;
    if (t0 == QLatin1String("ALTER")) {
        if (toks.contains(QStringLiteral("FOREIGN")) && toks.contains(QStringLiteral("KEY")))
            return DumpStatementBucket::Constraints;
        if (toks.contains(QStringLiteral("CONSTRAINT")) || toks.contains(QStringLiteral("PRIMARY")) ||
            toks.contains(QStringLiteral("UNIQUE")) || toks.contains(QStringLiteral("CHECK")))
            return DumpStatementBucket::Constraints;
        return DumpStatementBucket::Tables;
    }
    if (t0 == QLatin1String("CREATE")) {
        for (int i = 1; i < std::min<int>(int(toks.size()), 6); ++i) {
            const QString& tk = toks[i];
            if (tk == QLatin1String("TRIGGER")) return DumpStatementBucket::Triggers;
            if (tk == QLatin1String("INDEX")) return DumpStatementBucket::Indexes;
            if (tk == QLatin1String("VIEW")) return DumpStatementBucket::Views;
            if (tk == QLatin1String("TYPE"))
                return dialect == sql::Dialect::Cassandra ? DumpStatementBucket::Other : DumpStatementBucket::Routines;
            if (tk == QLatin1String("PROCEDURE") || tk == QLatin1String("FUNCTION") ||
                tk == QLatin1String("PACKAGE") || tk == QLatin1String("AGGREGATE"))
                return DumpStatementBucket::Routines;
            if (tk == QLatin1String("TABLE") || tk == QLatin1String("TIMESERIES")) return DumpStatementBucket::Tables;
        }
    }
    if (t0 == QLatin1String("COMMENT"))
        return DumpStatementBucket::Tables;
    if (t0 == QLatin1String("DROP")) {
        const QString& t1 = toks.value(1);
        if (t1 == QLatin1String("TRIGGER")) return DumpStatementBucket::Triggers;
        if (t1 == QLatin1String("INDEX")) return DumpStatementBucket::Indexes;
        if (t1 == QLatin1String("VIEW")) return DumpStatementBucket::Views;
        if (t1 == QLatin1String("PROCEDURE") || t1 == QLatin1String("FUNCTION") || t1 == QLatin1String("PACKAGE"))
            return DumpStatementBucket::Routines;
        return DumpStatementBucket::Tables;
    }
    return DumpStatementBucket::Other;
}

bool matchesAny(const QStringList& patterns, const QString& candidate) {
    if (candidate.isEmpty())
        return false;
    for (const QString& p : patterns) {
        if (matchDumpWildcard(p, candidate))
            return true;
    }
    return false;
}

QByteArray formatStatementTerminated(const QByteArray& stmt, sql::Dialect dialect) {
    QByteArray out = stmt.trimmed();
    if (out.isEmpty())
        return {};
    const std::string_view view(out.constData(), std::size_t(out.size()));
    if (dialect == sql::Dialect::Oracle && sql::isCompoundDefinition(view, dialect)) {
        if (out.endsWith("\n/"))
            return out + "\n\n";
        return out + (out.endsWith(';') ? "\n/\n\n" : ";\n/\n\n");
    }
    return out + (out.endsWith(';') ? "\n\n" : ";\n\n");
}

QString findCliExecutable(const QString& tool) {
    auto path = QStandardPaths::findExecutable(tool);
#ifdef Q_OS_MACOS
    if (path.isEmpty())
        path = QStandardPaths::findExecutable(tool, {QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/usr/local/bin")});
#endif
    return path;
}

QByteArray runCliToBytes(const QString& exe, const QStringList& args, const QProcessEnvironment& env,
                         const Cancellation& cancel, QString* error) {
    QProcess proc;
    proc.setProcessEnvironment(env);
    proc.setStandardInputFile(QProcess::nullDevice());
    proc.start(exe, args, QIODevice::ReadOnly);
    if (!proc.waitForStarted(5000)) {
        if (error) *error = proc.errorString();
        return {};
    }
    QByteArray stdoutBuf;
    QByteArray stderrBuf;
    constexpr qint64 kMaxBytes = 256LL * 1024 * 1024;
    while (proc.state() != QProcess::NotRunning) {
        if (cancel && cancel->load()) {
            proc.kill();
            proc.waitForFinished(3000);
            if (error) *error = quesail::trText(QStringLiteral("操作已停止"));
            return {};
        }
        stderrBuf = (stderrBuf + proc.readAllStandardError()).right(16384);
        stdoutBuf += proc.readAllStandardOutput();
        if (stdoutBuf.size() > kMaxBytes) {
            proc.kill();
            proc.waitForFinished(3000);
            if (error) *error = quesail::trText(QStringLiteral("导出内容超过单目标 256 MiB 缓冲上限。"));
            return {};
        }
        proc.waitForReadyRead(100);
    }
    stderrBuf = (stderrBuf + proc.readAllStandardError()).right(16384);
    stdoutBuf += proc.readAllStandardOutput();
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (error) {
            *error = stderrBuf.isEmpty()
                ? quesail::trText(QStringLiteral("客户端退出代码 %1")).arg(proc.exitCode())
                : QString::fromUtf8(stderrBuf).trimmed();
        }
        return {};
    }
    return stdoutBuf;
}

struct SplitFileName {
    QString baseName;
    QString extSuffix;
};

SplitFileName splitFileNameAndExt(const QString& fileName) {
    const qsizetype lastDot = fileName.lastIndexOf(QLatin1Char('.'));
    if (lastDot <= 0)
        return {fileName, QString{}};
    QString base = fileName.left(lastDot);
    QString ext = fileName.mid(lastDot);
    const QString lowerExt = ext.mid(1).toLower();
    if (lowerExt == QLatin1String("gz") || lowerExt == QLatin1String("zst") ||
        lowerExt == QLatin1String("lz4") || lowerExt == QLatin1String("bz2") ||
        lowerExt == QLatin1String("xz")) {
        const qsizetype prevDot = base.lastIndexOf(QLatin1Char('.'));
        if (prevDot > 0) {
            ext = base.mid(prevDot) + ext;
            base = base.left(prevDot);
        }
    }
    return {base, ext};
}

QString splitTrailingSequence(const QString& baseName, int* nextSeq) {
    static const QRegularExpression kSeqSuffix(QStringLiteral(R"(\((\d+)\)$)"));
    const auto match = kSeqSuffix.match(baseName);
    if (match.hasMatch()) {
        bool ok = false;
        const int existing = match.captured(1).toInt(&ok);
        if (ok && existing >= 0) {
            if (nextSeq)
                *nextSeq = existing + 1;
            return baseName.left(match.capturedStart(0));
        }
    }
    if (nextSeq)
        *nextSeq = 1;
    return baseName;
}

std::mutex& dumpPathMutex() {
    static std::mutex mu;
    return mu;
}

QSet<QString>& reservedDumpPaths() {
    static QSet<QString> paths;
    return paths;
}

QString resolveUniqueFilePathUnlocked(const QString& desiredPath, bool overwrite, const QSet<QString>* reserved) {
    const QFileInfo info(desiredPath);
    const QString absPath = info.absoluteFilePath();
    if (overwrite)
        return absPath;
    auto isTaken = [&](const QString& p) {
        return QFileInfo::exists(p) || (reserved && reserved->contains(p));
    };
    if (!isTaken(absPath))
        return absPath;
    const QString dirPath = info.absolutePath();
    const SplitFileName parts = splitFileNameAndExt(info.fileName());
    int nextSeq = 1;
    const QString cleanBase = splitTrailingSequence(parts.baseName, &nextSeq);
    for (int seq = nextSeq; seq <= 100000; ++seq) {
        const QString candidate = QDir(dirPath).filePath(
            QStringLiteral("%1(%2)%3").arg(cleanBase).arg(seq).arg(parts.extSuffix));
        if (!isTaken(candidate))
            return candidate;
    }
    return absPath;
}

QString resolveUniqueDirPathUnlocked(const QString& desiredDirPath, bool overwrite, const QSet<QString>* reserved) {
    const QString absDir = QDir::cleanPath(QFileInfo(desiredDirPath).absoluteFilePath());
    if (overwrite)
        return absDir;
    auto isTaken = [&](const QString& p) {
        return QFileInfo::exists(p) || (reserved && reserved->contains(p));
    };
    if (!isTaken(absDir))
        return absDir;
    const QFileInfo info(absDir);
    const QString parentDir = info.absolutePath();
    int nextSeq = 1;
    const QString cleanBase = splitTrailingSequence(info.fileName(), &nextSeq);
    for (int seq = nextSeq; seq <= 100000; ++seq) {
        const QString candidate = QDir(parentDir).filePath(
            QStringLiteral("%1(%2)").arg(cleanBase).arg(seq));
        if (!isTaken(candidate))
            return candidate;
    }
    return absDir;
}

bool saveBytesVerified(const QString& path, const QByteArray& bytes, bool overwrite,
                       QString* error, QString* actualPathOut = nullptr) {
    QString resolvedPath;
    bool reservedHere = false;
    {
        std::lock_guard<std::mutex> lock(dumpPathMutex());
        resolvedPath = resolveUniqueFilePathUnlocked(path, overwrite, &reservedDumpPaths());
        if (!overwrite) {
            reservedDumpPaths().insert(resolvedPath);
            reservedHere = true;
        }
    }
    const auto releaseGuard = qScopeGuard([&] {
        if (reservedHere) {
            std::lock_guard<std::mutex> lock(dumpPathMutex());
            reservedDumpPaths().remove(resolvedPath);
        }
    });

    const QFileInfo info(resolvedPath);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error) *error = quesail::trText(QStringLiteral("无法创建输出目录：%1")).arg(info.absolutePath());
        return false;
    }
    if (info.exists() && !overwrite) {
        if (error) *error = quesail::trText(QStringLiteral("目标文件已存在：%1")).arg(info.absoluteFilePath());
        return false;
    }
    QSaveFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    if (!bytes.isEmpty() && file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        if (error) *error = file.errorString();
        return false;
    }
    if (!file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    const QFileInfo check(info.absoluteFilePath());
    if (!check.exists() || !check.isFile() || (check.size() == 0 && !bytes.isEmpty())) {
        if (error) *error = quesail::trText(QStringLiteral("未能生成有效的导出文件：%1")).arg(info.absoluteFilePath());
        return false;
    }
    if (actualPathOut)
        *actualPathOut = check.absoluteFilePath();
    return true;
}

QByteArray dumpSingleTargetRawSql(const ConnectionProfile& profile,
                                  const DumpConfig& config,
                                  const DumpTargetItem& target,
                                  const TaskContext& task,
                                  bool* alreadyFiltered) {
    if (alreadyFiltered) *alreadyFiltered = false;
    auto scoped = profile;
    scoped.advanced.initialSql.clear();
    if (!target.database.isEmpty())
        scoped.database = target.database;

    const bool withData = target.includeData && config.content.includeData;
    const bool withStructure = config.content.includeStructure;

    if (profile.driver == DatabaseKind::Dameng) {
        DamengSchemaExportOptions opts;
        opts.includeStructure = withStructure;
        opts.includeData = withData;
        opts.includeIndexes = target.includeIndexes && config.content.includeIndexes;
        opts.includeConstraints = target.includeConstraints && config.content.includeConstraints;
        opts.includeTriggers = target.includeTriggers && config.content.includeTriggers;
        opts.includeViews = config.content.includeViews;
        opts.includeRoutines = config.content.includeRoutines;
        opts.includeGrants = config.content.includeGrants;
        opts.cycleFreeOrder = config.content.cycleFreeOrder;
        opts.addDropStatements = config.content.addDropStatements;
        opts.omitSchemaQualifier = config.content.omitSchemaQualifier &&
                                   !(config.outputMode == DumpOutputMode::SingleFile && config.targets.size() > 1);
        opts.excludeTablePatterns = config.excludeTablePatterns;
        opts.globalWhereClause = config.globalWhereClause;
        opts.tableWhereClauses = config.tableWhereClauses;
        if (!target.table.isEmpty())
            opts.includeTablePatterns << target.table;
        else if (!config.tableFilterPattern.trimmed().isEmpty())
            opts.includeTablePatterns << parseDumpPatternList(config.tableFilterPattern);

        auto db = connectDatabase(scoped);
        QByteArray out;
        QBuffer buf(&out);
        buf.open(QIODevice::WriteOnly);
        writeDamengSchemaSql(*db, target.schema.isEmpty() ? profile.user.toUpper() : target.schema, buf, task, opts);
        if (alreadyFiltered) *alreadyFiltered = true;
        return out;
    }

    if (profile.driver == DatabaseKind::Oracle) {
        auto db = connectDatabase(scoped);
        QByteArray out;
        QBuffer buf(&out);
        buf.open(QIODevice::WriteOnly);
        writeOracleSchemaSql(*db, target.schema.isEmpty() ? profile.user.toUpper() : target.schema, buf, task, withData);
        return out;
    }

    if (isMySqlFamily(profile.driver)) {
        const QString dbName = target.database.isEmpty() ? (target.schema.isEmpty() ? profile.database : target.schema) : target.database;
        const bool maria = profile.driver == DatabaseKind::MariaDB;
        const QString tool = findCliExecutable(maria ? QStringLiteral("mariadb-dump") : QStringLiteral("mysqldump"));
        if (usesFastMysqlDump(profile.driver) || profile.ssh.enabled || tool.isEmpty() || profile.http.enabled) {
            MysqlFastDumpOptions opts;
            opts.includeStructure = withStructure;
            opts.includeData = withData;
            opts.includeIndexes = target.includeIndexes && config.content.includeIndexes;
            opts.includeConstraints = target.includeConstraints && config.content.includeConstraints;
            opts.includeTriggers = target.includeTriggers && config.content.includeTriggers;
            opts.includeViews = config.content.includeViews && target.table.isEmpty();
            opts.includeRoutines = config.content.includeRoutines && target.table.isEmpty();
            opts.includeEvents = config.content.includeRoutines && target.table.isEmpty();
            opts.includePartitions = config.content.includePartitions;
            opts.cycleFreeOrder = config.content.cycleFreeOrder;
            opts.addDropStatements = config.content.addDropStatements;
            opts.omitSchemaQualifier = config.content.omitSchemaQualifier &&
                !(config.outputMode == DumpOutputMode::SingleFile && config.targets.size() > 1);
            opts.parallelism = config.tableParallelism > 1
                ? config.tableParallelism
                : (config.parallelism > 1 ? config.parallelism : 6);
            opts.excludeTablePatterns = config.excludeTablePatterns;
            opts.globalWhereClause = config.globalWhereClause;
            opts.tableWhereClauses = config.tableWhereClauses;
            if (!target.table.isEmpty())
                opts.includeTablePatterns << target.table;
            else if (!config.tableFilterPattern.trimmed().isEmpty())
                opts.includeTablePatterns << parseDumpPatternList(config.tableFilterPattern);

            QByteArray out;
            QBuffer buf(&out);
            buf.open(QIODevice::WriteOnly);
            writeMysqlFastDumpSql(scoped, dbName, buf, task, opts);
            if (alreadyFiltered) {
                *alreadyFiltered = (config.outputMode != DumpOutputMode::SplitByObject &&
                                    opts.includeIndexes && opts.includeConstraints);
            }
            return out;
        }

        if (!tool.isEmpty() && !profile.ssh.enabled && !profile.http.enabled) {
            QTemporaryFile optFile;
            if (optFile.open()) {
                auto escapeOpt = [](QString s) {
                    s.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
                    return QLatin1Char('"') + s + QLatin1Char('"');
                };
                const auto mode = !profile.tls ? "DISABLED" :
                    profile.ssl.verification == SslVerification::Identity ? "VERIFY_IDENTITY" :
                    profile.ssl.verification == SslVerification::CertificateAuthority ? "VERIFY_CA" : "REQUIRED";
                QString settings = QStringLiteral("[client]\nhost=%1\nuser=%2\nport=%3\npassword=%4\n")
                    .arg(escapeOpt(profile.host), escapeOpt(profile.user), QString::number(profile.port), escapeOpt(profile.password));
                if (!maria)
                    settings += QStringLiteral("ssl-mode=") + QString::fromLatin1(mode) + QLatin1Char('\n');
                optFile.write(settings.toUtf8());
                optFile.flush();
                optFile.close();
                auto env = QProcessEnvironment::systemEnvironment();
                env.remove(QStringLiteral("MYSQL_PWD"));
                bool includeNoLoginPaths = !maria;
                bool includeSetGtidPurged = !maria;
                bool includeColumnStatisticsOff = !maria;
                QString err;
                QByteArray raw;
                for (int attempt = 0; attempt < 3; ++attempt) {
                    err.clear();
                    const QStringList args = buildMysqlDumpCliArgs(
                        profile, config, target, optFile.fileName(), withStructure, withData,
                        includeNoLoginPaths, includeSetGtidPurged, includeColumnStatisticsOff, true);
                    raw = runCliToBytes(tool, args, env, task.cancel, &err);
                    if (err.isEmpty())
                        return raw;
                    bool retriedFlag = false;
                    if (includeNoLoginPaths && err.contains(QStringLiteral("unknown option '--no-login-paths'"), Qt::CaseInsensitive)) {
                        includeNoLoginPaths = false;
                        retriedFlag = true;
                    }
                    if (includeSetGtidPurged && err.contains(QStringLiteral("unknown option '--set-gtid-purged"), Qt::CaseInsensitive)) {
                        includeSetGtidPurged = false;
                        retriedFlag = true;
                    }
                    if (includeColumnStatisticsOff &&
                        (err.contains(QStringLiteral("unknown variable 'column-statistics'"), Qt::CaseInsensitive) ||
                         err.contains(QStringLiteral("unknown option '--column-statistics"), Qt::CaseInsensitive))) {
                        includeColumnStatisticsOff = false;
                        retriedFlag = true;
                    }
                    if (!retriedFlag)
                        break;
                }
                throw std::runtime_error(err.toStdString());
            }
        }
        throw std::runtime_error(quesail::trText(QStringLiteral("未找到 mysqldump / mariadb-dump 或当前连接不支持 CLI 转储。")).toStdString());
    }

    if (profile.driver == DatabaseKind::SQLite) {
        QByteArray out;
        QBuffer buf(&out);
        buf.open(QIODevice::WriteOnly);
        const QString err = exportSqliteDatabaseSql(scoped, QStringLiteral("main"), withData, buf, task.cancel);
        if (!err.isEmpty())
            throw std::runtime_error(err.toStdString());
        return out;
    }

    // Fallback to existing temporary-file exporters for SQL Server, PG wire, DuckDB, Firebird, DB2, etc.
    QTemporaryDir tmp;
    if (!tmp.isValid())
        throw std::runtime_error(quesail::trText(QStringLiteral("无法创建临时目录用于导出。")).toStdString());
    const QString tmpFile = tmp.filePath(QStringLiteral("dump.sql"));
    CatalogNode node;
    node.database = scoped.database;
    node.schema = target.schema;
    node.kind = target.schema.isEmpty() ? QStringLiteral("database") : QStringLiteral("schema");
    node.name = node.object = target.schema.isEmpty() ? scoped.database : target.schema;

    QString err;
    if (profile.driver == DatabaseKind::SQLServer) {
        CatalogNode msNode = node;
        if (!target.table.isEmpty()) {
            msNode.kind = QStringLiteral("table");
            msNode.schema = target.schema.isEmpty() ? QStringLiteral("dbo") : target.schema;
            msNode.name = msNode.object = target.table;
        }
        err = exportSqlServerSchemaSql(scoped, msNode, tmpFile, task, withData);
    } else if (profile.driver == DatabaseKind::CockroachDb) {
        err = exportCockroachSchemaSql(scoped, node, tmpFile, task, withData);
    } else if (profile.driver == DatabaseKind::TimescaleDb) {
        err = exportTimescaleSql(scoped, node, tmpFile, task, withData);
    } else if (usesPostgresDatabaseCatalogJdbc(profile.driver) || usesTypedPgwireValues(profile.driver) ||
               usesGaussCatalog(profile.driver) || usesPostgresCoordinator(profile.driver) ||
               usesRenamedPostgresCatalog(profile.driver) || profile.driver == DatabaseKind::HighGo ||
               profile.driver == DatabaseKind::Vastbase || profile.driver == DatabaseKind::PolarDbPostgres ||
               profile.driver == DatabaseKind::IvorySql || profile.driver == DatabaseKind::YugabyteDb ||
               profile.driver == DatabaseKind::Doltgres ||
               profile.driver == DatabaseKind::PostgreSQL || profile.driver == DatabaseKind::CustomPostgres) {
        CatalogNode pgNode = node;
        if (!target.table.isEmpty()) {
            pgNode.kind = QStringLiteral("table");
            pgNode.schema = target.schema.isEmpty() ? QStringLiteral("public") : target.schema;
            pgNode.name = pgNode.object = target.table;
        }
        err = exportPgwireSql(scoped, pgNode, tmpFile, task, withData);
    } else if (profile.driver == DatabaseKind::DuckDb) {
        err = exportDuckDbSchemaSql(scoped, node, tmpFile, task);
    } else if (profile.driver == DatabaseKind::Firebird) {
        err = exportFirebirdSchemaSql(scoped, node, tmpFile, task, withData);
    } else if (profile.driver == DatabaseKind::Db2) {
        err = exportDb2SchemaSql(scoped, node, tmpFile, task);
    } else if (profile.driver == DatabaseKind::Dolt) {
        err = exportDoltDatabaseSql(scoped, node, tmpFile, withData, task);
    } else if (profile.driver == DatabaseKind::ClickHouse) {
        err = exportClickHouseDatabaseSql(scoped, node, tmpFile, task);
    } else if (isCqlFamily(profile.driver)) {
        const QString ks = !target.schema.isEmpty() ? target.schema : (!scoped.database.isEmpty() ? scoped.database : QString{});
        CatalogNode cqlNode;
        if (!target.table.isEmpty()) {
            cqlNode.kind = QStringLiteral("table");
            cqlNode.schema = ks;
            cqlNode.object = cqlNode.name = target.table;
        } else if (!ks.isEmpty()) {
            cqlNode.kind = QStringLiteral("schema");
            cqlNode.schema = cqlNode.name = cqlNode.object = ks;
        } else {
            cqlNode.kind = QStringLiteral("database");
            cqlNode.name = profile.name;
        }
        CqlDumpOptions opts;
        opts.includeStructure = withStructure;
        opts.includeData = withData;
        opts.includeTablePatterns = !target.table.isEmpty()
            ? QStringList{target.table}
            : parseDumpPatternList(config.tableFilterPattern);
        opts.excludeTablePatterns = config.excludeTablePatterns;
        opts.globalWhereClause = config.globalWhereClause;
        opts.tableWhereClauses = config.tableWhereClauses;
        err = exportCqlDumpSql(scoped, cqlNode, tmpFile, task, opts);
    } else if (profile.driver == DatabaseKind::IoTDb) {
        CatalogNode iotNode;
        iotNode.database = scoped.database;
        iotNode.tableProperties[QStringLiteral("iotdbTable")] = profile.iotdbTable;
        if (!target.table.isEmpty()) {
            iotNode.kind = profile.iotdbTable ? QStringLiteral("table") : QStringLiteral("iotdbDevice");
            iotNode.name = iotNode.object = target.table;
        } else {
            iotNode.kind = QStringLiteral("database");
            iotNode.name = iotNode.object = scoped.database;
        }
        err = exportIoTDbSql(scoped, iotNode, tmpFile, task, withData);
    } else {
        throw std::runtime_error(quesail::trText(QStringLiteral("当前数据库驱动暂不支持通用可配置转储：%1"))
                                     .arg(databaseKindName(profile.driver)).toStdString());
    }
    if (!err.isEmpty())
        throw std::runtime_error(err.toStdString());
    QFile f(tmpFile);
    if (!f.open(QIODevice::ReadOnly))
        throw std::runtime_error(f.errorString().toStdString());
    return f.readAll();
}

} // namespace

QByteArray DumpSplitBuckets::combinedSql(bool cycleFreeOrder) const {
    QByteArray out;
    const QList<DumpStatementBucket> order = cycleFreeOrder
        ? QList<DumpStatementBucket>{
              DumpStatementBucket::Other,
              DumpStatementBucket::PreTables,
              DumpStatementBucket::Tables,
              DumpStatementBucket::Views,
              DumpStatementBucket::Routines,
              DumpStatementBucket::Indexes,
              DumpStatementBucket::Data,
              DumpStatementBucket::Constraints,
              DumpStatementBucket::Triggers,
              DumpStatementBucket::Grants}
        : QList<DumpStatementBucket>{
              DumpStatementBucket::Other,
              DumpStatementBucket::PreTables,
              DumpStatementBucket::Tables,
              DumpStatementBucket::Constraints,
              DumpStatementBucket::Indexes,
              DumpStatementBucket::Views,
              DumpStatementBucket::Routines,
              DumpStatementBucket::Triggers,
              DumpStatementBucket::Grants,
              DumpStatementBucket::Data};
    for (auto b : order) {
        const auto chunk = sections.value(b);
        if (!chunk.isEmpty())
            out += chunk;
    }
    return out;
}

DumpSplitBuckets filterAndOrderDumpSql(
    const QByteArray& rawSql,
    sql::Dialect dialect,
    const DumpContentOptions& options,
    const QStringList& excludeTablePatterns,
    const QStringList& includeTablePatterns,
    const QString& sourceQualifier) {
    DumpSplitBuckets result;
    if (rawSql.trimmed().isEmpty())
        return result;

    const std::string_view source(rawSql.constData(), std::size_t(rawSql.size()));
    const sql::ScriptLimits limits{source.size() + 16, 200000};
    std::vector<sql::StatementSpan> spans;
    try {
        spans = sql::splitStatements(source, dialect, limits);
    } catch (const std::runtime_error&) {
        const auto lexed = sql::lex(source, dialect);
        bool hasNonComment = false;
        for (const auto& t : lexed.tokens) {
            if (t.kind != sql::TokenKind::Comment) {
                hasNonComment = true;
                break;
            }
        }
        if (!hasNonComment) {
            result.sections[DumpStatementBucket::Other] = rawSql;
            return result;
        }
        throw;
    }
    if (spans.empty()) {
        if (options.includeStructure)
            result.sections[DumpStatementBucket::Other] = rawSql;
        return result;
    }

    struct ParsedDumpStmt {
        QByteArray stmt;
        QStringList toks;
        DumpStatementBucket bucket = DumpStatementBucket::Other;
        QString targetTable;
        DumpPartitionRelation partRel;
    };
    std::vector<ParsedDumpStmt> parsed;
    parsed.reserve(spans.size());
    QHash<QString, QString> childToParent;

    for (const auto& span : spans) {
        const auto sv = sql::statementSource(source, span, dialect);
        const QByteArray stmt(sv.data(), int(sv.size()));
        if (stmt.trimmed().isEmpty())
            continue;
        const QStringList toks = nonCommentUpperTokens(stmt, dialect);
        if (toks.isEmpty())
            continue;
        ParsedDumpStmt entry;
        entry.bucket = classifyStatement(toks, dialect);
        entry.partRel = inspectDumpPartitionStatement(stmt, dialect);
        entry.targetTable = extractTargetTableName(stmt, toks, dialect);
        if (entry.partRel.isPartitionChildCreate || entry.partRel.isAttachPartition) {
            if (!entry.partRel.childTable.isEmpty() && !entry.partRel.parentTable.isEmpty())
                childToParent.insert(entry.partRel.childTable.toLower(), entry.partRel.parentTable.toLower());
        }
        entry.stmt = stmt;
        entry.toks = toks;
        parsed.push_back(std::move(entry));
    }

    QVector<DumpTableBucketEntry> tableEntries;
    for (const auto& p : parsed) {
        const DumpStatementBucket bucket = p.bucket;
        if (bucket == DumpStatementBucket::Data && !options.includeData) continue;
        if (bucket != DumpStatementBucket::Data && !options.includeStructure) continue;
        if (bucket == DumpStatementBucket::Indexes && !options.includeIndexes) continue;
        if (bucket == DumpStatementBucket::Constraints && !options.includeConstraints) continue;
        if (bucket == DumpStatementBucket::Triggers && !options.includeTriggers) continue;
        if (bucket == DumpStatementBucket::Views && !options.includeViews) continue;
        if (bucket == DumpStatementBucket::Routines && !options.includeRoutines) continue;
        if (bucket == DumpStatementBucket::Grants && !options.includeGrants) continue;
        if (!options.includePartitions) {
            if (bucket == DumpStatementBucket::PreTables) continue;
            if (p.partRel.isPartitionChildCreate || p.partRel.isAttachPartition) continue;
        }

        if (!excludeTablePatterns.isEmpty() || !includeTablePatterns.isEmpty()) {
            const QString& tbl = p.targetTable;
            if (!tbl.isEmpty()) {
                const QString rootParent = resolvePartitionRootParent(tbl, childToParent);
                const bool excluded = !excludeTablePatterns.isEmpty() &&
                    (matchesAny(excludeTablePatterns, tbl) ||
                     (!rootParent.isEmpty() && matchesAny(excludeTablePatterns, rootParent)));
                if (excluded) continue;
                const bool included = includeTablePatterns.isEmpty() ||
                    matchesAny(includeTablePatterns, tbl) ||
                    (!rootParent.isEmpty() && matchesAny(includeTablePatterns, rootParent));
                if (!included) continue;
            }
        }

        QByteArray workStmt = p.stmt;
        if (!options.includePartitions && bucket == DumpStatementBucket::Tables)
            workStmt = stripPartitionClauseFromCreateTable(workStmt, dialect);

        if (options.omitSchemaQualifier && !sourceQualifier.trimmed().isEmpty()) {
            bool dropStmt = false;
            const QByteArray rewritten = rewriteDumpStatementOmitQualifier(workStmt, dialect, sourceQualifier, &dropStmt);
            if (dropStmt || rewritten.trimmed().isEmpty())
                continue;
            workStmt = rewritten;
        }

        const QByteArray formatted = formatStatementTerminated(workStmt, dialect);
        if (bucket == DumpStatementBucket::Tables)
            tableEntries.append(DumpTableBucketEntry{formatted, p.targetTable, p.partRel});
        else
            result.sections[bucket] += formatted;
    }

    const QVector<QByteArray> orderedTables = orderTableBucketForPartitions(tableEntries);
    for (const QByteArray& chunk : orderedTables)
        result.sections[DumpStatementBucket::Tables] += chunk;
    return result;
}

bool compressGzipBytes(const QByteArray& input, int level, QByteArray* output, QString* error) {
    if (!output)
        return false;
    output->clear();
#ifdef QUESAIL_DUMP_ZLIB
    z_stream zs{};
    const int zLevel = std::clamp(level, 0, 9);
    // windowBits = 15 + 16 produces standard gzip framing.
    if (deflateInit2(&zs, zLevel, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        if (error) *error = quesail::trText(QStringLiteral("无法初始化 gzip 压缩器。"));
        return false;
    }
    zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.constData()));
    zs.avail_in = static_cast<uInt>(input.size());
    char buf[32768];
    int status = Z_OK;
    do {
        zs.next_out = reinterpret_cast<Bytef*>(buf);
        zs.avail_out = sizeof(buf);
        status = deflate(&zs, Z_FINISH);
        if (output->size() < static_cast<int>(zs.total_out))
            output->append(buf, static_cast<int>(zs.total_out) - output->size());
    } while (status == Z_OK);
    deflateEnd(&zs);
    if (status != Z_STREAM_END) {
        if (error) *error = quesail::trText(QStringLiteral("gzip 压缩失败。"));
        return false;
    }
    return true;
#else
    Q_UNUSED(input);
    Q_UNUSED(level);
    if (error) *error = quesail::trText(QStringLiteral("当前构建未启用 ZLIB，无法执行 gzip 压缩。"));
    return false;
#endif
}

QString resolveUniqueDumpOutputPath(const QString& desiredPath, bool overwrite) {
    std::lock_guard<std::mutex> lock(dumpPathMutex());
    return resolveUniqueFilePathUnlocked(desiredPath, overwrite, &reservedDumpPaths());
}

QString resolveUniqueDumpDirectoryPath(const QString& desiredDirPath, bool overwrite) {
    std::lock_guard<std::mutex> lock(dumpPathMutex());
    return resolveUniqueDirPathUnlocked(desiredDirPath, overwrite, &reservedDumpPaths());
}

QStringList writeDumpOutputFiles(
    const QString& basePath,
    const QByteArray& content,
    qint64 splitFileSizeMb,
    bool compress,
    int compressionLevel,
    bool overwrite,
    QString* error) {
    QStringList written;
    const QFileInfo fi(basePath);
    QString stemPath = fi.absolutePath() + QLatin1Char('/') + fi.completeBaseName();
    QString ext = fi.suffix().isEmpty() ? QStringLiteral("sql") : fi.suffix();
    if (ext.compare(QStringLiteral("gz"), Qt::CaseInsensitive) == 0) {
        const QFileInfo inner(fi.completeBaseName());
        stemPath = fi.absolutePath() + QLatin1Char('/') + inner.completeBaseName();
        ext = inner.suffix().isEmpty() ? QStringLiteral("sql") : inner.suffix();
    }
    const qint64 maxPartBytes = splitFileSizeMb > 0 ? splitFileSizeMb * 1024LL * 1024LL : 0;

    auto emitPart = [&](const QString& targetBase, const QByteArray& rawPart) -> bool {
        QByteArray payload = rawPart;
        QString finalPath = targetBase;
        if (compress) {
            QByteArray gz;
            if (!compressGzipBytes(rawPart, compressionLevel, &gz, error))
                return false;
            payload = std::move(gz);
            if (!finalPath.endsWith(QStringLiteral(".gz"), Qt::CaseInsensitive))
                finalPath += QStringLiteral(".gz");
        }
        QString actualPath;
        if (!saveBytesVerified(finalPath, payload, overwrite, error, &actualPath))
            return false;
        written << actualPath;
        return true;
    };

    if (maxPartBytes <= 0 || content.size() <= maxPartBytes) {
        const QString path = stemPath + QLatin1Char('.') + ext;
        if (!emitPart(path, content))
            return {};
        return written;
    }

    QString effectiveStemPath = stemPath;
    if (!overwrite) {
        const QString extWithGz = (compress && !ext.endsWith(QStringLiteral("gz"), Qt::CaseInsensitive))
            ? (ext + QStringLiteral(".gz"))
            : ext;
        const QFileInfo stemFi(stemPath);
        const QString dirPath = stemFi.absolutePath();
        int nextSeq = 1;
        const QString cleanBase = splitTrailingSequence(stemFi.fileName(), &nextSeq);
        auto firstPartPath = [&](const QString& s) {
            return QStringLiteral("%1_part001.%2").arg(s, extWithGz);
        };
        if (QFileInfo::exists(firstPartPath(effectiveStemPath))) {
            for (int seq = nextSeq; seq <= 100000; ++seq) {
                const QString candidateStem = QDir(dirPath).filePath(
                    QStringLiteral("%1(%2)").arg(cleanBase).arg(seq));
                if (!QFileInfo::exists(firstPartPath(candidateStem))) {
                    effectiveStemPath = candidateStem;
                    break;
                }
            }
        }
    }

    int partNo = 1;
    qsizetype start = 0;
    while (start < content.size()) {
        qsizetype end = std::min<qsizetype>(start + maxPartBytes, content.size());
        if (end < content.size()) {
            const qsizetype sep = content.lastIndexOf("\n\n", end);
            if (sep > start)
                end = sep + 2;
        }
        const QString partPath = QStringLiteral("%1_part%2.%3")
            .arg(effectiveStemPath)
            .arg(partNo++, 3, 10, QLatin1Char('0'))
            .arg(ext);
        if (!emitPart(partPath, content.mid(start, end - start)))
            return {};
        start = end;
    }
    return written;
}

QStringList writeSplitObjectDirectory(
    const QString& targetDirectory,
    const DumpSplitBuckets& buckets,
    const DumpContentOptions& options,
    bool compress,
    int compressionLevel,
    bool overwrite,
    QString* error) {
    QString resolvedDir;
    bool reservedHere = false;
    {
        std::lock_guard<std::mutex> lock(dumpPathMutex());
        resolvedDir = resolveUniqueDirPathUnlocked(targetDirectory, overwrite, &reservedDumpPaths());
        if (!QDir().mkpath(resolvedDir)) {
            if (error) *error = quesail::trText(QStringLiteral("无法创建拆分输出目录：%1")).arg(resolvedDir);
            return {};
        }
        if (!overwrite) {
            reservedDumpPaths().insert(resolvedDir);
            reservedHere = true;
        }
    }
    const auto releaseGuard = qScopeGuard([&] {
        if (reservedHere) {
            std::lock_guard<std::mutex> lock(dumpPathMutex());
            reservedDumpPaths().remove(resolvedDir);
        }
    });

    QDir dir(resolvedDir);
    const QVector<QPair<DumpStatementBucket, QString>> files = {
        {DumpStatementBucket::PreTables, QStringLiteral("00b_partition_objects.sql")},
        {DumpStatementBucket::Tables, QStringLiteral("01_tables.sql")},
        {DumpStatementBucket::Views, QStringLiteral("02_views.sql")},
        {DumpStatementBucket::Routines, QStringLiteral("03_routines.sql")},
        {DumpStatementBucket::Indexes, QStringLiteral("04_indexes.sql")},
        {DumpStatementBucket::Data, QStringLiteral("05_data.sql")},
        {DumpStatementBucket::Constraints, QStringLiteral("06_constraints.sql")},
        {DumpStatementBucket::Triggers, QStringLiteral("07_triggers.sql")},
        {DumpStatementBucket::Grants, QStringLiteral("08_grants.sql")},
        {DumpStatementBucket::Other, QStringLiteral("09_other.sql")},
    };
    QStringList written;
    QStringList manifest;
    manifest << QStringLiteral("-- Quesail split-by-object dump manifest");
    manifest << QStringLiteral("-- Cycle-free order: %1").arg(options.cycleFreeOrder ? QStringLiteral("ON") : QStringLiteral("OFF"));
    for (const auto& entry : files) {
        const QByteArray body = buckets.sections.value(entry.first);
        if (body.trimmed().isEmpty())
            continue;
        QString filePath = dir.filePath(entry.second);
        QByteArray payload = body;
        if (compress) {
            QByteArray gz;
            if (!compressGzipBytes(body, compressionLevel, &gz, error))
                return {};
            payload = std::move(gz);
            filePath += QStringLiteral(".gz");
        }
        QString actualPath;
        if (!saveBytesVerified(filePath, payload, overwrite, error, &actualPath))
            return {};
        written << actualPath;
        manifest << QStringLiteral("-- %1 (%2 bytes)").arg(QFileInfo(actualPath).fileName()).arg(payload.size());
    }
    const QString manifestPath = dir.filePath(QStringLiteral("00_manifest.sql"));
    QString actualManifestPath;
    if (!saveBytesVerified(manifestPath, (manifest.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8(),
                           overwrite, error, &actualManifestPath))
        return {};
    written.prepend(actualManifestPath);
    return written;
}

QStringList buildMysqlDumpCliArgs(
    const ConnectionProfile& profile,
    const DumpConfig& config,
    const DumpTargetItem& target,
    const QString& defaultsFilePath,
    bool withStructure,
    bool withData,
    bool includeNoLoginPaths,
    bool includeSetGtidPurged,
    bool includeColumnStatisticsOff,
    bool includeCompress) {
    const bool maria = profile.driver == DatabaseKind::MariaDB;
    QStringList args{QStringLiteral("--defaults-file=") + defaultsFilePath};
    if (!maria && includeNoLoginPaths)
        args << QStringLiteral("--no-login-paths");
    if (maria) {
        args << (profile.tls ? QStringLiteral("--ssl") : QStringLiteral("--skip-ssl"));
        if (profile.tls && profile.ssl.verification != SslVerification::Encryption)
            args << QStringLiteral("--ssl-verify-server-cert");
    }
    if (profile.advanced.socketFile.isEmpty()) {
        args << QStringLiteral("--protocol=TCP");
    } else {
        args << QStringLiteral("--protocol=SOCKET")
             << (QStringLiteral("--socket=") + profile.advanced.socketFile);
    }
    if (includeCompress && profile.advanced.socketFile.isEmpty() && !isLoopbackHost(profile.host))
        args << QStringLiteral("--compress");
    if (profile.tls) {
        if (!profile.ssl.caFile.isEmpty()) args << (QStringLiteral("--ssl-ca=") + profile.ssl.caFile);
        if (!profile.ssl.certificateFile.isEmpty()) args << (QStringLiteral("--ssl-cert=") + profile.ssl.certificateFile);
        if (!profile.ssl.keyFile.isEmpty()) args << (QStringLiteral("--ssl-key=") + profile.ssl.keyFile);
        if (!profile.ssl.tlsVersions.isEmpty()) args << (QStringLiteral("--tls-version=") + profile.ssl.tlsVersions);
        if (!profile.ssl.ciphers.isEmpty()) args << (QStringLiteral("--ssl-cipher=") + profile.ssl.ciphers);
    }
    args << QStringLiteral("--single-transaction")
         << QStringLiteral("--quick")
         << QStringLiteral("--no-tablespaces")
         << QStringLiteral("--hex-blob");
    if (!maria && includeColumnStatisticsOff)
        args << QStringLiteral("--column-statistics=0");
    if (!maria && includeSetGtidPurged)
        args << QStringLiteral("--set-gtid-purged=OFF");
    if (withStructure && !withData)
        args << QStringLiteral("--no-data");
    if (!withStructure && withData)
        args << QStringLiteral("--no-create-info");
    args << ((target.includeTriggers && config.content.includeTriggers)
                 ? QStringLiteral("--triggers")
                 : QStringLiteral("--skip-triggers"));
    if (config.content.includeRoutines)
        args << QStringLiteral("--routines");
    if (config.content.addDropStatements)
        args << QStringLiteral("--add-drop-table");
    const QString dbName = target.database.isEmpty() ? target.schema : target.database;
    for (const QString& ex : config.excludeTablePatterns) {
        if (!ex.contains(QLatin1Char('*')) && !ex.contains(QLatin1Char('?'))) {
            const QString full = ex.contains(QLatin1Char('.')) ? ex : (dbName + QLatin1Char('.') + ex);
            args << (QStringLiteral("--ignore-table=") + full);
        }
    }
    args << QStringLiteral("--") << dbName;
    if (!target.table.isEmpty())
        args << target.table;
    return args;
}

DumpExecutionResult executeConfigurableDump(
    const ConnectionProfile& profile,
    const DumpConfig& config,
    const QVector<int>& targetIndices,
    const TaskContext& task,
    const std::function<void(const DumpTargetProgress&)>& onProgress) {
    DumpExecutionResult overall;
    const QVector<int> indices = [&] {
        if (!targetIndices.isEmpty())
            return targetIndices;
        QVector<int> all;
        all.reserve(config.targets.size());
        for (int i = 0; i < config.targets.size(); ++i)
            all.append(i);
        return all;
    }();
    overall.targetResults.resize(int(indices.size()));
    const sql::Dialect dialect = profile.driver == DatabaseKind::IoTDb
        ? scriptDialect(profile.driver, profile.iotdbTable)
        : lexicalDialectFor(profile.driver);
    const QString batchStamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMddHHmmss"));

    // Coalesce multi-table MySQL SingleFile dumps into one parallel fast-dump pass
    // (one shared SSH tunnel + one batched metadata fetch + one snapshot).
    if (usesFastMysqlDump(profile.driver) &&
        config.outputMode == DumpOutputMode::SingleFile &&
        indices.size() > 1) {
        const auto& first = config.targets.at(indices.at(0));
        const QString sharedDb = first.database.isEmpty()
            ? (first.schema.isEmpty() ? profile.database : first.schema)
            : first.database;
        bool canCoalesce = !sharedDb.isEmpty();
        QStringList tableNames;
        tableNames.reserve(int(indices.size()));
        for (int s = 0; s < int(indices.size()) && canCoalesce; ++s) {
            const auto& t = config.targets.at(indices.at(s));
            const QString tDb = t.database.isEmpty()
                ? (t.schema.isEmpty() ? profile.database : t.schema)
                : t.database;
            if (t.table.isEmpty() || tDb != sharedDb ||
                t.includeData != first.includeData ||
                t.includeIndexes != first.includeIndexes ||
                t.includeConstraints != first.includeConstraints ||
                t.includeTriggers != first.includeTriggers) {
                canCoalesce = false;
                break;
            }
            tableNames << t.table;
        }
        if (canCoalesce) {
            QElapsedTimer timer;
            timer.start();
            for (int s = 0; s < int(indices.size()); ++s) {
                const int idx = indices.at(s);
                DumpTargetProgress prog;
                prog.targetIndex = idx;
                prog.targetLabel = config.targets.at(idx).label();
                prog.state = DumpTargetRunState::Running;
                prog.phase = quesail::trText(QStringLiteral("正在批量并行导出"));
                overall.targetResults[s] = prog;
                if (onProgress) onProgress(prog);
            }
            try {
                if (task.cancel && task.cancel->load())
                    throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
                MysqlFastDumpOptions opts;
                opts.includeStructure = config.content.includeStructure;
                opts.includeData = config.content.includeData && first.includeData;
                opts.includeIndexes = config.content.includeIndexes && first.includeIndexes;
                opts.includeConstraints = config.content.includeConstraints && first.includeConstraints;
                opts.includeTriggers = config.content.includeTriggers && first.includeTriggers;
                opts.includeViews = false;
                opts.includeRoutines = false;
                opts.includeEvents = false;
                opts.includePartitions = config.content.includePartitions;
                opts.cycleFreeOrder = config.content.cycleFreeOrder;
                opts.addDropStatements = config.content.addDropStatements;
                opts.omitSchemaQualifier = false;
                opts.parallelism = config.tableParallelism > 1
                    ? config.tableParallelism
                    : (config.parallelism > 1 ? config.parallelism : 6);
                opts.includeTablePatterns = tableNames;
                opts.excludeTablePatterns = config.excludeTablePatterns;
                opts.globalWhereClause = config.globalWhereClause;
                opts.tableWhereClauses = config.tableWhereClauses;

                ConnectionProfile scoped = profile;
                scoped.database = sharedDb;
                scoped.advanced.initialSql.clear();
                QByteArray rawSql;
                QBuffer buf(&rawSql);
                buf.open(QIODevice::WriteOnly);
                writeMysqlFastDumpSql(scoped, sharedDb, buf, task, opts);

                QByteArray finalSql = rawSql;
                if (!opts.includeIndexes || !opts.includeConstraints) {
                    DumpContentOptions eff = config.content;
                    eff.includeData = opts.includeData;
                    eff.includeIndexes = opts.includeIndexes;
                    eff.includeConstraints = opts.includeConstraints;
                    eff.includeTriggers = opts.includeTriggers;
                    eff.omitSchemaQualifier = false;
                    finalSql = filterAndOrderDumpSql(
                        rawSql, dialect, eff, config.excludeTablePatterns, tableNames, sharedDb)
                        .combinedSql(eff.cycleFreeOrder);
                }

                QString writeErr;
                QString singleTargetPath = config.outputPath;
                if (QFileInfo(singleTargetPath).isDir()) {
                    const QString fileStem = sanitizeFileStem(
                        profile.name.isEmpty() ? QStringLiteral("quesail") : profile.name) +
                        QLatin1Char('-') + batchStamp;
                    singleTargetPath = QDir(singleTargetPath).filePath(fileStem + QStringLiteral(".sql"));
                }
                const QStringList files = writeDumpOutputFiles(
                    singleTargetPath, finalSql, config.splitFileSizeMb,
                    config.compress, config.compressionLevel, config.overwriteExisting, &writeErr);
                if (!writeErr.isEmpty() || files.isEmpty()) {
                    throw std::runtime_error(
                        (writeErr.isEmpty() ? quesail::trText(QStringLiteral("未能写入合并转储文件。")) : writeErr)
                            .toStdString());
                }
                qint64 totalBytes = 0;
                for (const QString& p : files)
                    totalBytes += QFileInfo(p).size();
                overall.allOutputFiles = files;
                for (int s = 0; s < int(indices.size()); ++s) {
                    auto& r = overall.targetResults[s];
                    r.state = DumpTargetRunState::Succeeded;
                    r.percent = 100;
                    r.phase = quesail::trText(QStringLiteral("已完成"));
                    r.elapsedMs = timer.elapsed();
                    r.bytesWritten = totalBytes;
                    r.outputFiles = files;
                    if (onProgress) onProgress(r);
                }
                return overall;
            } catch (const std::exception& ex) {
                const bool isCancel = task.cancel && task.cancel->load();
                const QString errText = QString::fromUtf8(ex.what());
                overall.allSucceeded = false;
                if (isCancel)
                    overall.cancelled = true;
                for (int s = 0; s < int(indices.size()); ++s) {
                    auto& r = overall.targetResults[s];
                    r.state = isCancel ? DumpTargetRunState::Cancelled : DumpTargetRunState::Failed;
                    r.elapsedMs = timer.elapsed();
                    r.error = errText;
                    r.phase = isCancel ? quesail::trText(QStringLiteral("已取消")) : quesail::trText(QStringLiteral("失败"));
                    if (!isCancel)
                        overall.failedTargetIndices.append(r.targetIndex);
                    if (onProgress) onProgress(r);
                }
                return overall;
            }
        }
    }

    const bool canParallel = config.parallelism > 1 && indices.size() > 1;
    const int workerCount = canParallel ? std::min<int>(config.parallelism, int(indices.size())) : 1;

    std::mutex mu;
    QVector<QByteArray> slotOutputs(int(indices.size()));
    QByteArray singleFileCombined;
    std::atomic<int> cursor{0};

    auto runOne = [&](int slot) {
        const int idx = indices[slot];
        const auto& target = config.targets.at(idx);
        DumpTargetProgress prog;
        prog.targetIndex = idx;
        prog.targetLabel = target.label();
        prog.state = DumpTargetRunState::Running;
        prog.phase = quesail::trText(QStringLiteral("正在连接并准备导出"));
        if (onProgress) onProgress(prog);

        QElapsedTimer timer;
        timer.start();
        try {
            if (task.cancel && task.cancel->load())
                throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());

            bool alreadyFiltered = false;
            const QByteArray rawSql = dumpSingleTargetRawSql(profile, config, target, task, &alreadyFiltered);

            DumpContentOptions eff = config.content;
            eff.includeData = eff.includeData && target.includeData;
            eff.includeIndexes = eff.includeIndexes && target.includeIndexes;
            eff.includeConstraints = eff.includeConstraints && target.includeConstraints;
            eff.includeTriggers = eff.includeTriggers && target.includeTriggers;
            const bool allowOmitQualifier = config.content.omitSchemaQualifier &&
                !(config.outputMode == DumpOutputMode::SingleFile && config.targets.size() > 1);
            eff.omitSchemaQualifier = allowOmitQualifier;
            const QString sourceQualifier = !target.schema.isEmpty() ? target.schema
                : (profile.driver == DatabaseKind::Oracle || profile.driver == DatabaseKind::Dameng) ? profile.user.toUpper()
                : (profile.driver == DatabaseKind::SQLServer) ? QStringLiteral("dbo")
                : (profile.driver == DatabaseKind::PostgreSQL || profile.driver == DatabaseKind::CustomPostgres ||
                   usesPostgresDatabaseCatalogJdbc(profile.driver) || usesTypedPgwireValues(profile.driver) ||
                   profile.driver == DatabaseKind::CockroachDb || profile.driver == DatabaseKind::TimescaleDb)
                    ? QStringLiteral("public")
                : (!target.database.isEmpty() ? target.database : profile.database);
            const bool compress = config.compress || target.compress;

            QStringList includePats;
            if (!target.table.isEmpty())
                includePats << target.table;
            else if (!config.tableFilterPattern.trimmed().isEmpty())
                includePats << parseDumpPatternList(config.tableFilterPattern);

            DumpSplitBuckets buckets;
            QByteArray finalSql;
            if (alreadyFiltered && config.outputMode != DumpOutputMode::SplitByObject) {
                finalSql = rawSql;
            } else {
                buckets = filterAndOrderDumpSql(
                    rawSql, dialect, eff, config.excludeTablePatterns, includePats, sourceQualifier);
                finalSql = buckets.combinedSql(eff.cycleFreeOrder);
            }

            QString writeErr;
            QStringList files;
            const QString baseStem = sanitizeFileStem(
                (profile.name.isEmpty() ? QStringLiteral("quesail") : profile.name) + QLatin1Char('-') + target.label());
            const QString stem = baseStem + QLatin1Char('-') + batchStamp;
            if (config.outputMode == DumpOutputMode::SingleFile) {
                QByteArray slotBytes;
                slotBytes += QStringLiteral("-- ===== Target: %1 =====\n").arg(target.label()).toUtf8();
                slotBytes += finalSql;
                if (!finalSql.endsWith('\n'))
                    slotBytes += '\n';
                slotBytes += '\n';
                slotOutputs[slot] = std::move(slotBytes);
                prog.bytesWritten = finalSql.size();
            } else if (config.outputMode == DumpOutputMode::SplitByObject) {
                const QString outDir = QDir(config.outputPath).filePath(stem);
                files = writeSplitObjectDirectory(outDir, buckets, eff, compress, config.compressionLevel, config.overwriteExisting, &writeErr);
                if (!writeErr.isEmpty())
                    throw std::runtime_error(writeErr.toStdString());
            } else {
                const QString outFile = QDir(config.outputPath).filePath(stem + QStringLiteral(".sql"));
                files = writeDumpOutputFiles(outFile, finalSql, config.splitFileSizeMb, compress, config.compressionLevel, config.overwriteExisting, &writeErr);
                if (!writeErr.isEmpty())
                    throw std::runtime_error(writeErr.toStdString());
            }

            qint64 totalBytes = prog.bytesWritten;
            for (const QString& p : files)
                totalBytes += QFileInfo(p).size();
            prog.state = DumpTargetRunState::Succeeded;
            prog.percent = 100;
            prog.phase = quesail::trText(QStringLiteral("已完成"));
            prog.elapsedMs = timer.elapsed();
            prog.bytesWritten = totalBytes;
            prog.outputFiles = files;

            std::lock_guard<std::mutex> lock(mu);
            overall.allOutputFiles << files;
        } catch (const std::exception& ex) {
            const bool isCancel = task.cancel && task.cancel->load();
            prog.state = isCancel ? DumpTargetRunState::Cancelled : DumpTargetRunState::Failed;
            prog.elapsedMs = timer.elapsed();
            prog.error = QString::fromUtf8(ex.what());
            prog.phase = isCancel ? quesail::trText(QStringLiteral("已取消")) : quesail::trText(QStringLiteral("失败"));
            std::lock_guard<std::mutex> lock(mu);
            overall.allSucceeded = false;
            if (isCancel)
                overall.cancelled = true;
            else
                overall.failedTargetIndices.append(idx);
        }

        overall.targetResults[slot] = prog;
        if (onProgress) onProgress(prog);
    };

    if (workerCount <= 1) {
        for (int s = 0; s < indices.size(); ++s)
            runOne(s);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(std::size_t(workerCount));
        for (int w = 0; w < workerCount; ++w) {
            workers.emplace_back([&] {
                for (;;) {
                    const int s = cursor.fetch_add(1);
                    if (s >= indices.size())
                        break;
                    runOne(s);
                }
            });
        }
        for (auto& th : workers)
            th.join();
    }

    if (config.outputMode == DumpOutputMode::SingleFile) {
        for (int s = 0; s < int(slotOutputs.size()); ++s)
            singleFileCombined += slotOutputs.at(s);
    }

    if (config.outputMode == DumpOutputMode::SingleFile && !singleFileCombined.isEmpty()) {
        QString writeErr;
        QString singleTargetPath = config.outputPath;
        if (QFileInfo(singleTargetPath).isDir()) {
            const QString fileStem = sanitizeFileStem(
                profile.name.isEmpty() ? QStringLiteral("quesail") : profile.name) +
                QLatin1Char('-') + batchStamp;
            singleTargetPath = QDir(singleTargetPath).filePath(fileStem + QStringLiteral(".sql"));
        }
        const QStringList files = writeDumpOutputFiles(
            singleTargetPath, singleFileCombined, config.splitFileSizeMb,
            config.compress, config.compressionLevel, config.overwriteExisting, &writeErr);
        if (!writeErr.isEmpty() || files.isEmpty()) {
            overall.allSucceeded = false;
            for (auto& r : overall.targetResults) {
                if (r.state == DumpTargetRunState::Succeeded) {
                    r.state = DumpTargetRunState::Failed;
                    r.phase = quesail::trText(QStringLiteral("失败"));
                    r.error = writeErr.isEmpty() ? quesail::trText(QStringLiteral("未能写入合并转储文件。")) : writeErr;
                    overall.failedTargetIndices.append(r.targetIndex);
                    if (onProgress) onProgress(r);
                }
            }
        } else {
            overall.allOutputFiles = files;
            for (auto& r : overall.targetResults) {
                if (r.state == DumpTargetRunState::Succeeded) {
                    r.outputFiles = files;
                    if (onProgress) onProgress(r);
                }
            }
        }
    }
    return overall;
}

} // namespace quesail
