// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mariadb_backup.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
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

} // namespace quesail
