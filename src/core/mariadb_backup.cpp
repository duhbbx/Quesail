// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mariadb_backup.hpp"
#include "quesail/i18n.hpp"
#include "quesail/mariadb_ops.hpp"

#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>
#include <stdexcept>

namespace quesail {
namespace {

bool hasUnsafeShellChars(const QString &s) {
    static const QString kBad = QStringLiteral(";&|`$()<>\n\r'\"");
    for (const QChar ch : s) {
        if (kBad.contains(ch))
            return true;
    }
    return false;
}

void ensureSafeArg(const QString &value) {
    if (hasUnsafeShellChars(value)) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("参数包含不安全字符，已拒绝生成命令")).toStdString());
    }
}

QString quoteCliPath(const QString &path) {
    const QString trimmed = path.trimmed();
    ensureSafeArg(trimmed);
    if (trimmed.contains(QLatin1Char(' ')))
        return QStringLiteral("\"%1\"").arg(trimmed);
    return trimmed;
}

QString readStatus(const QHash<QString, QString> &vars, const char *key) {
    const QString k = QString::fromLatin1(key);
    auto it = vars.constFind(k);
    if (it != vars.constEnd())
        return it.value().trimmed();
    it = vars.constFind(k.toLower());
    if (it != vars.constEnd())
        return it.value().trimmed();
    return {};
}

} // namespace

QString buildMariaDbBackupCommand(const MariaDbBackupSpec &spec) {
    const QString target = spec.targetDir.trimmed();
    if (target.isEmpty()) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("请填写热备目标目录")).toStdString());
    }
    ensureSafeArg(target);

    QStringList args;
    args << QStringLiteral("mariadb-backup");

    if (!spec.defaultsFile.trimmed().isEmpty()) {
        ensureSafeArg(spec.defaultsFile.trimmed());
        args << QStringLiteral("--defaults-file=%1").arg(quoteCliPath(spec.defaultsFile));
    }

    switch (spec.mode) {
    case MariaDbBackupMode::FullBackup:
        args << QStringLiteral("--backup");
        break;
    case MariaDbBackupMode::IncrementalBackup: {
        const QString base = spec.incrementalBaseDir.trimmed();
        if (base.isEmpty()) {
            throw std::invalid_argument(
                quesail::trText(QStringLiteral("增量热备需要指定基准目录")).toStdString());
        }
        ensureSafeArg(base);
        args << QStringLiteral("--backup");
        args << QStringLiteral("--incremental-basedir=%1").arg(quoteCliPath(base));
        break;
    }
    case MariaDbBackupMode::Prepare:
        args << QStringLiteral("--prepare");
        break;
    case MariaDbBackupMode::CopyBack:
        args << QStringLiteral("--copy-back");
        break;
    }

    args << QStringLiteral("--target-dir=%1").arg(quoteCliPath(target));

    if (spec.mode == MariaDbBackupMode::FullBackup ||
        spec.mode == MariaDbBackupMode::IncrementalBackup) {
        if (!spec.host.trimmed().isEmpty()) {
            ensureSafeArg(spec.host.trimmed());
            args << QStringLiteral("--host=%1").arg(spec.host.trimmed());
        }
        if (spec.port > 0 && spec.port <= 65535)
            args << QStringLiteral("--port=%1").arg(spec.port);
        if (!spec.user.trimmed().isEmpty()) {
            ensureSafeArg(spec.user.trimmed());
            args << QStringLiteral("--user=%1").arg(spec.user.trimmed());
        }
        if (spec.throttleIops > 0)
            args << QStringLiteral("--throttle=%1").arg(spec.throttleIops);
    }

    if (spec.parallelThreads > 1 && spec.mode != MariaDbBackupMode::CopyBack)
        args << QStringLiteral("--parallel=%1").arg(spec.parallelThreads);

    if (!spec.extraFlags.trimmed().isEmpty()) {
        const QString extra = spec.extraFlags.trimmed();
        ensureSafeArg(extra);
        args << extra;
    }

    QString cmd = args.join(QLatin1Char(' '));
    if (spec.streamMbstream && (spec.mode == MariaDbBackupMode::FullBackup ||
                                spec.mode == MariaDbBackupMode::IncrementalBackup)) {
        cmd += QStringLiteral(" --stream=mbstream");
        if (spec.compressGzip)
            cmd += QStringLiteral(" | gzip -c > %1/backup.mbstream.gz").arg(quoteCliPath(target));
        else
            cmd += QStringLiteral(" > %1/backup.mbstream").arg(quoteCliPath(target));
    }
    return cmd;
}

MariaDbGaleraConflictReport parseMariaDbGaleraConflictReport(const QHash<QString, QString> &statusVars) {
    MariaDbGaleraConflictReport rep;
    const QString ready = readStatus(statusVars, "wsrep_ready");
    const QString cStatus = readStatus(statusVars, "wsrep_cluster_status");
    if (ready.isEmpty() && cStatus.isEmpty())
        return rep;

    rep.isGalera = true;
    rep.clusterStatus = cStatus;
    rep.localStateComment = readStatus(statusVars, "wsrep_local_state_comment");
    rep.wsrepReady = (ready.compare(QStringLiteral("ON"), Qt::CaseInsensitive) == 0);
    rep.clusterSize = readStatus(statusVars, "wsrep_cluster_size").toInt();
    rep.localCertFailures = readStatus(statusVars, "wsrep_local_cert_failures").toLongLong();
    rep.localBfAborts = readStatus(statusVars, "wsrep_local_bf_aborts").toLongLong();
    rep.flowControlPaused = readStatus(statusVars, "wsrep_flow_control_paused").toDouble();
    rep.flowControlSent = readStatus(statusVars, "wsrep_flow_control_sent").toLongLong();
    rep.flowControlRecv = readStatus(statusVars, "wsrep_flow_control_recv").toLongLong();
    rep.flowControlStatus = readStatus(statusVars, "wsrep_flow_control_status");
    rep.donorNode = readStatus(statusVars, "wsrep_sst_donor");
    rep.incomingAddresses = readStatus(statusVars, "wsrep_incoming_addresses");

    if (!rep.wsrepReady || rep.clusterStatus.compare(QStringLiteral("Primary"), Qt::CaseInsensitive) != 0) {
        rep.diagnostics << quesail::trText(QStringLiteral("节点当前未处于 Primary/Ready 状态（status=%1，ready=%2），请检查网络分区或仲裁节点。"))
                               .arg(rep.clusterStatus, ready);
    }
    if (rep.flowControlPaused > 0.05 ||
        rep.flowControlStatus.compare(QStringLiteral("ON"), Qt::CaseInsensitive) == 0) {
        rep.diagnostics << quesail::trText(QStringLiteral("检测到 Galera 流控阻塞（paused=%1，sent=%2，recv=%3），建议排查慢从节点或增大 slave_threads。"))
                               .arg(QString::number(rep.flowControlPaused, 'f', 3))
                               .arg(rep.flowControlSent)
                               .arg(rep.flowControlRecv);
    }
    if (rep.localCertFailures > 0 || rep.localBfAborts > 0) {
        rep.diagnostics << quesail::trText(QStringLiteral("检测到写集认证冲突或 BF 中止（cert_failures=%1，bf_aborts=%2），建议避免多节点并发更新热点行。"))
                               .arg(rep.localCertFailures)
                               .arg(rep.localBfAborts);
    }
    if (rep.localStateComment.compare(QStringLiteral("Donor/Desynced"), Qt::CaseInsensitive) == 0) {
        rep.diagnostics << quesail::trText(QStringLiteral("当前节点正作为 SST Donor 同步数据，写吞吐可能暂时下降。"));
    }
    if (rep.diagnostics.isEmpty()) {
        rep.diagnostics << quesail::trText(QStringLiteral("Galera 集群状态健康：无明显认证冲突或流控阻塞。"));
    }
    return rep;
}

MariaDbInnoDbDeadlockReport parseMariaDbInnoDbDeadlock(const QString &engineStatusText) {
    MariaDbInnoDbDeadlockReport rep;
    const int startIdx = engineStatusText.indexOf(QStringLiteral("LATEST DETECTED DEADLOCK"), 0, Qt::CaseInsensitive);
    if (startIdx < 0)
        return rep;

    QString block = engineStatusText.mid(startIdx);
    const int endIdx = block.indexOf(QStringLiteral("\n------------\n"), 24);
    if (endIdx > 0)
        block = block.left(endIdx);

    rep.found = true;
    static const QRegularExpression tsRe(QStringLiteral("(\\d{4}-\\d{2}-\\d{2} \\d{2}:\\d{2}:\\d{2})"));
    const auto tsMatch = tsRe.match(block);
    if (tsMatch.hasMatch())
        rep.timestamp = tsMatch.captured(1);

    static const QRegularExpression victimRe(QStringLiteral("\\*\\*\\* WE ROLL BACK TRANSACTION \\((\\d+)\\)"));
    const auto vMatch = victimRe.match(block);
    if (vMatch.hasMatch())
        rep.victimIndex = vMatch.captured(1).toInt();

    static const QRegularExpression txnHeaderRe(QStringLiteral("\\*\\*\\* \\((\\d+)\\) TRANSACTION:"));
    QList<int> positions;
    QList<int> indices;
    auto it = txnHeaderRe.globalMatch(block);
    while (it.hasNext()) {
        const auto m = it.next();
        positions.append(int(m.capturedStart()));
        indices.append(m.captured(1).toInt());
    }

    static const QRegularExpression threadRe(QStringLiteral("MySQL thread id (\\d+),\\s*OS thread handle [^,]+,\\s*query id \\d+\\s+([^\\n]+)"));
    static const QRegularExpression waitRe(QStringLiteral("\\*\\*\\* \\((\\d+)\\) WAITING FOR THIS LOCK TO BE GRANTED:\\s*\\n([^\\n]+)"));
    static const QRegularExpression holdRe(QStringLiteral("\\*\\*\\* \\((\\d+)\\) HOLDS THE LOCK\\(S\\):\\s*\\n([^\\n]+)"));

    QHash<int, QString> waits;
    auto wit = waitRe.globalMatch(block);
    while (wit.hasNext()) {
        const auto m = wit.next();
        waits.insert(m.captured(1).toInt(), m.captured(2).trimmed());
    }
    QHash<int, QString> holds;
    auto hit = holdRe.globalMatch(block);
    while (hit.hasNext()) {
        const auto m = hit.next();
        holds.insert(m.captured(1).toInt(), m.captured(2).trimmed());
    }

    for (int i = 0; i < int(positions.size()); ++i) {
        const int begin = positions.at(i);
        const int nextPos = (i + 1 < int(positions.size())) ? positions.at(i + 1) : block.size();
        const QString slice = block.mid(begin, nextPos - begin);
        const int txnIdx = indices.at(i);

        MariaDbInnoDbDeadlockTxn txn;
        txn.txnIndex = txnIdx;
        const auto tm = threadRe.match(slice);
        if (tm.hasMatch()) {
            txn.threadId = tm.captured(1);
            txn.hostUser = tm.captured(2).trimmed();
        }
        const QStringList lines = slice.split(QLatin1Char('\n'));
        bool captureSql = false;
        QStringList sqlLines;
        for (const QString &ln : lines) {
            const QString t = ln.trimmed();
            if (t.startsWith(QStringLiteral("*** ("), Qt::CaseInsensitive) &&
                (t.contains(QStringLiteral("WAITING FOR"), Qt::CaseInsensitive) ||
                 t.contains(QStringLiteral("HOLDS THE LOCK"), Qt::CaseInsensitive) ||
                 t.contains(QStringLiteral("WE ROLL BACK"), Qt::CaseInsensitive))) {
                break;
            }
            if (captureSql) {
                if (!t.isEmpty())
                    sqlLines << t;
                continue;
            }
            if (t.contains(QStringLiteral("MySQL thread id"), Qt::CaseInsensitive))
                captureSql = true;
        }
        txn.queryText = sqlLines.join(QLatin1Char(' '));
        txn.waitingLock = waits.value(txnIdx);
        txn.holdingLock = holds.value(txnIdx);
        rep.transactions.append(std::move(txn));
    }

    rep.summary = quesail::trText(QStringLiteral("检测到死锁（时间=%1，涉及事务=%2，回滚牺牲事务=%3）"))
                      .arg(rep.timestamp.isEmpty() ? QStringLiteral("-") : rep.timestamp)
                      .arg(int(rep.transactions.size()))
                      .arg(rep.victimIndex);
    return rep;
}

MariaDbGaleraConflictReport inspectMariaDbGaleraDiagnostics(const ConnectionProfile &profile,
                                                            const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    const QueryResult res = db->execute(
        QStringLiteral("SHOW GLOBAL STATUS LIKE 'wsrep_%'"),
        QueryLimits{512, 2 * 1024 * 1024, 65536},
        cancel);
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    QHash<QString, QString> vars;
    for (const auto &row : res.rows) {
        if (row.size() >= 2)
            vars.insert(row.at(0).toString().trimmed(), row.at(1).toString().trimmed());
    }
    return parseMariaDbGaleraConflictReport(vars);
}

MariaDbInnoDbDeadlockReport inspectMariaDbLatestDeadlock(const ConnectionProfile &profile,
                                                         const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    const QueryResult res = db->execute(
        QStringLiteral("SHOW ENGINE INNODB STATUS"),
        QueryLimits{16, 4 * 1024 * 1024, 1024 * 1024},
        cancel);
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    if (res.rows.isEmpty() || res.rows.at(0).size() < 3)
        return {};
    return parseMariaDbInnoDbDeadlock(res.rows.at(0).at(2).toString());
}

QVector<MariaDbUnusedIndexInfo> parseMariaDbUnusedIndexes(const QVector<QStringList> &definedIndexes,
                                                          const QSet<QString> &usedIndexKeys) {
    QVector<MariaDbUnusedIndexInfo> out;
    for (const QStringList &row : definedIndexes) {
        if (row.size() < 4)
            continue;
        const QString schema = row.at(0).trimmed();
        const QString table = row.at(1).trimmed();
        const QString indexName = row.at(2).trimmed();
        const QString cols = row.at(3).trimmed();
        if (schema.isEmpty() || table.isEmpty() || indexName.isEmpty())
            continue;
        if (indexName.compare(QStringLiteral("PRIMARY"), Qt::CaseInsensitive) == 0)
            continue;
        const QString key = QStringLiteral("%1.%2.%3").arg(schema, table, indexName).toLower();
        if (usedIndexKeys.contains(key))
            continue;
        MariaDbUnusedIndexInfo info;
        info.schema = schema;
        info.table = table;
        info.indexName = indexName;
        info.columns = cols;
        info.dropSql = QStringLiteral("ALTER TABLE %1.%2 DROP INDEX %3;")
                           .arg(mariaDbQuoteIdent(schema),
                                mariaDbQuoteIdent(table),
                                mariaDbQuoteIdent(indexName));
        out.append(std::move(info));
    }
    return out;
}

MariaDbUserStatReport inspectMariaDbUserStats(const ConnectionProfile &profile,
                                              const Cancellation &cancel) {
    MariaDbUserStatReport rep;
    auto db = connectDatabase(profile);

    const QueryResult flagRes = db->execute(
        QStringLiteral("SHOW GLOBAL VARIABLES LIKE 'userstat'"),
        QueryLimits{8, 65536, 4096},
        cancel);
    if (!flagRes.error.isEmpty())
        throw std::runtime_error(flagRes.error.toStdString());
    if (!flagRes.rows.isEmpty() && flagRes.rows.at(0).size() >= 2) {
        const QString val = flagRes.rows.at(0).at(1).toString().trimmed();
        rep.userstatEnabled = (val.compare(QStringLiteral("ON"), Qt::CaseInsensitive) == 0 ||
                               val == QLatin1String("1"));
    }
    if (!rep.userstatEnabled) {
        rep.notice = quesail::trText(
            QStringLiteral("当前实例未开启 userstat（SET GLOBAL userstat = 1），仅返回未启用提示。"));
        return rep;
    }

    QSet<QString> used;
    const QueryResult idxStatRes = db->execute(
        QStringLiteral("SELECT TABLE_SCHEMA, TABLE_NAME, INDEX_NAME FROM information_schema.INDEX_STATISTICS "
                       "WHERE ROWS_READ > 0"),
        QueryLimits{5000, 4 * 1024 * 1024, 65536},
        cancel);
    if (idxStatRes.error.isEmpty()) {
        for (const auto &row : idxStatRes.rows) {
            if (row.size() >= 3) {
                used.insert(QStringLiteral("%1.%2.%3")
                                .arg(row.at(0).toString(), row.at(1).toString(), row.at(2).toString())
                                .toLower());
            }
        }
    }

    const QueryResult defIdxRes = db->execute(
        QStringLiteral("SELECT TABLE_SCHEMA, TABLE_NAME, INDEX_NAME, "
                       "GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR ',') "
                       "FROM information_schema.STATISTICS "
                       "WHERE NON_UNIQUE = 1 AND INDEX_NAME <> 'PRIMARY' "
                       "AND TABLE_SCHEMA NOT IN ('mysql','information_schema','performance_schema','sys') "
                       "GROUP BY TABLE_SCHEMA, TABLE_NAME, INDEX_NAME "
                       "ORDER BY TABLE_SCHEMA, TABLE_NAME, INDEX_NAME"),
        QueryLimits{2000, 4 * 1024 * 1024, 65536},
        cancel);
    if (defIdxRes.error.isEmpty()) {
        QVector<QStringList> defs;
        defs.reserve(int(defIdxRes.rows.size()));
        for (const auto &row : defIdxRes.rows) {
            if (row.size() >= 4) {
                defs.append(QStringList{row.at(0).toString(), row.at(1).toString(),
                                        row.at(2).toString(), row.at(3).toString()});
            }
        }
        rep.unusedIndexes = parseMariaDbUnusedIndexes(defs, used);
    }

    const QueryResult tblRes = db->execute(
        QStringLiteral("SELECT TABLE_SCHEMA, TABLE_NAME, ROWS_READ, ROWS_CHANGED, ROWS_CHANGED_X_INDEXES "
                       "FROM information_schema.TABLE_STATISTICS "
                       "WHERE TABLE_SCHEMA NOT IN ('mysql','information_schema','performance_schema','sys') "
                       "ORDER BY (ROWS_READ + ROWS_CHANGED) DESC LIMIT 20"),
        QueryLimits{50, 1024 * 1024, 65536},
        cancel);
    if (tblRes.error.isEmpty()) {
        for (const auto &row : tblRes.rows) {
            if (row.size() < 5) continue;
            MariaDbHotTableStat st;
            st.schema = row.at(0).toString();
            st.table = row.at(1).toString();
            st.rowsRead = row.at(2).toLongLong();
            st.rowsChanged = row.at(3).toLongLong();
            st.rowsChangedXIndexes = row.at(4).toLongLong();
            rep.hotTables.append(std::move(st));
        }
    }

    const QueryResult usrRes = db->execute(
        QStringLiteral("SELECT USER, TOTAL_CONNECTIONS, ROWS_READ, ROWS_SENT, BYTES_SENT, CPU_TIME "
                       "FROM information_schema.USER_STATISTICS "
                       "ORDER BY ROWS_READ DESC LIMIT 20"),
        QueryLimits{50, 1024 * 1024, 65536},
        cancel);
    if (usrRes.error.isEmpty()) {
        for (const auto &row : usrRes.rows) {
            if (row.size() < 6) continue;
            MariaDbUserStatEntry e;
            e.user = row.at(0).toString();
            e.totalConnections = row.at(1).toLongLong();
            e.rowsRead = row.at(2).toLongLong();
            e.rowsSent = row.at(3).toLongLong();
            e.bytesSent = row.at(4).toLongLong();
            e.cpuTimeSec = row.at(5).toDouble();
            rep.topUsers.append(std::move(e));
        }
    }
    return rep;
}

QStringList buildMariaDbBackupArgv(const MariaDbBackupSpec &spec) {
    const QString target = spec.targetDir.trimmed();
    if (target.isEmpty()) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("请填写热备目标目录")).toStdString());
    }
    ensureSafeArg(target);

    QStringList argv;
    if (!spec.defaultsFile.trimmed().isEmpty()) {
        ensureSafeArg(spec.defaultsFile.trimmed());
        argv << QStringLiteral("--defaults-file=%1").arg(spec.defaultsFile.trimmed());
    }
    switch (spec.mode) {
    case MariaDbBackupMode::FullBackup:
        argv << QStringLiteral("--backup");
        break;
    case MariaDbBackupMode::IncrementalBackup: {
        const QString base = spec.incrementalBaseDir.trimmed();
        if (base.isEmpty()) {
            throw std::invalid_argument(
                quesail::trText(QStringLiteral("增量热备需要指定基准目录")).toStdString());
        }
        ensureSafeArg(base);
        argv << QStringLiteral("--backup");
        argv << QStringLiteral("--incremental-basedir=%1").arg(base);
        break;
    }
    case MariaDbBackupMode::Prepare:
        argv << QStringLiteral("--prepare");
        break;
    case MariaDbBackupMode::CopyBack:
        argv << QStringLiteral("--copy-back");
        break;
    }
    argv << QStringLiteral("--target-dir=%1").arg(target);
    if (spec.mode == MariaDbBackupMode::FullBackup ||
        spec.mode == MariaDbBackupMode::IncrementalBackup) {
        if (!spec.host.trimmed().isEmpty()) {
            ensureSafeArg(spec.host.trimmed());
            argv << QStringLiteral("--host=%1").arg(spec.host.trimmed());
        }
        if (spec.port > 0 && spec.port <= 65535)
            argv << QStringLiteral("--port=%1").arg(spec.port);
        if (!spec.user.trimmed().isEmpty()) {
            ensureSafeArg(spec.user.trimmed());
            argv << QStringLiteral("--user=%1").arg(spec.user.trimmed());
        }
        if (spec.throttleIops > 0)
            argv << QStringLiteral("--throttle=%1").arg(spec.throttleIops);
    }
    if (spec.parallelThreads > 1 && spec.mode != MariaDbBackupMode::CopyBack)
        argv << QStringLiteral("--parallel=%1").arg(spec.parallelThreads);
    if (spec.streamMbstream && (spec.mode == MariaDbBackupMode::FullBackup ||
                                spec.mode == MariaDbBackupMode::IncrementalBackup)) {
        argv << QStringLiteral("--stream=mbstream");
    }
    return argv;
}

QStringList buildMariaDbFlashbackArgv(const QStringList &binlogFiles,
                                      const QString &database,
                                      const QString &table,
                                      const QString &startDatetime,
                                      const QString &stopDatetime) {
    QStringList files;
    for (const QString &f : binlogFiles) {
        const QString t = f.trimmed();
        if (!t.isEmpty()) {
            ensureSafeArg(t);
            files << t;
        }
    }
    if (files.isEmpty()) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("请至少指定一个 binlog 文件路径")).toStdString());
    }
    QStringList argv;
    argv << QStringLiteral("--flashback");
    if (!database.trimmed().isEmpty()) {
        ensureSafeArg(database.trimmed());
        argv << QStringLiteral("--database=%1").arg(database.trimmed());
    }
    if (!table.trimmed().isEmpty()) {
        ensureSafeArg(table.trimmed());
        argv << QStringLiteral("--table=%1").arg(table.trimmed());
    }
    if (!startDatetime.trimmed().isEmpty()) {
        ensureSafeArg(startDatetime.trimmed());
        argv << QStringLiteral("--start-datetime=%1").arg(startDatetime.trimmed());
    }
    if (!stopDatetime.trimmed().isEmpty()) {
        ensureSafeArg(stopDatetime.trimmed());
        argv << QStringLiteral("--stop-datetime=%1").arg(stopDatetime.trimmed());
    }
    argv << files;
    return argv;
}

MariaDbCliRunResult runMariaDbCliTool(const QString &program,
                                      const QStringList &args,
                                      const Cancellation &cancel,
                                      const QString &outputFilePath,
                                      int maxOutputBytes) {
    MariaDbCliRunResult res;
    const QString exe = QStandardPaths::findExecutable(program.trimmed());
    if (exe.isEmpty()) {
        res.error = quesail::trText(QStringLiteral("未找到可执行文件：%1，请先安装对应 MariaDB 客户端工具。")).arg(program);
        return res;
    }
    QProcess proc;
    proc.setProcessChannelMode(outputFilePath.trimmed().isEmpty()
                                   ? QProcess::MergedChannels
                                   : QProcess::SeparateChannels);
    QFile outFile;
    if (!outputFilePath.trimmed().isEmpty()) {
        outFile.setFileName(outputFilePath.trimmed());
        if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            res.error = quesail::trText(QStringLiteral("无法写入输出文件：%1")).arg(outputFilePath);
            return res;
        }
    }

    proc.start(exe, args);
    if (!proc.waitForStarted(5000)) {
        res.error = quesail::trText(QStringLiteral("启动 %1 失败：%2")).arg(program, proc.errorString());
        return res;
    }

    QByteArray buf;
    const int cap = std::max(1024, maxOutputBytes);
    auto drain = [&] {
        if (outFile.isOpen()) {
            const QByteArray stdOut = proc.readAllStandardOutput();
            if (!stdOut.isEmpty())
                outFile.write(stdOut);
            const QByteArray errChunk = proc.readAllStandardError();
            if (!errChunk.isEmpty()) {
                if (int(buf.size()) < cap)
                    buf.append(errChunk.left(cap - int(buf.size())));
                else
                    res.truncated = true;
            }
        } else {
            const QByteArray chunk = proc.readAll();
            if (!chunk.isEmpty()) {
                if (int(buf.size()) < cap)
                    buf.append(chunk.left(cap - int(buf.size())));
                else
                    res.truncated = true;
            }
        }
    };

    while (proc.state() != QProcess::NotRunning) {
        if (cancel && cancel->load()) {
            res.cancelled = true;
            proc.terminate();
            if (!proc.waitForFinished(1500))
                proc.kill();
            break;
        }
        proc.waitForReadyRead(100);
        drain();
    }
    drain();
    if (outFile.isOpen())
        outFile.close();

    res.exitCode = proc.exitCode();
    res.output = QString::fromUtf8(buf);
    if (!res.cancelled && res.exitCode != 0 && res.error.isEmpty())
        res.error = quesail::trText(QStringLiteral("命令退出码：%1")).arg(res.exitCode);
    return res;
}

} // namespace quesail
