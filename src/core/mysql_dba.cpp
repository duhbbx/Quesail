// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mysql_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QHash>
#include <QRegularExpression>
#include <stdexcept>

namespace quesail {
namespace {

constexpr QueryLimits kMysqlDbaLimits{200, 4 * 1024 * 1024, 65536, false};

bool hasControlChar(const QString &value) {
    for (int i = 0; i < int(value.size()); ++i) {
        const ushort code = value.at(i).unicode();
        if (code < 0x20 || code == 0x7f)
            return true;
    }
    return false;
}

QString validateNoSqlCommentOrSemi(const QString &raw, const QString &label) {
    if (hasControlChar(raw) || raw.contains(QLatin1Char(';')) ||
        raw.contains(QStringLiteral("--")) || raw.contains(QStringLiteral("/*")) ||
        raw.contains(QStringLiteral("*/"))) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 包含非法字符")).arg(label).toStdString());
    }
    return raw;
}

QString validateIdentifier(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 不能为空")).arg(label).toStdString());
    }
    if (int(trimmed.size()) > 64) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 长度超过 64 个字符")).arg(label).toStdString());
    }
    validateNoSqlCommentOrSemi(trimmed, label);
    return trimmed;
}

QString validateCliArg(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (hasControlChar(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 包含非法换行或控制字符")).arg(label).toStdString());
    }
    static const QRegularExpression kPwdArgRx(
        QStringLiteral("(?:^|\\s)(?:--password\\s*=|-p(?=['\"]|[^\\s]))"),
        QRegularExpression::CaseInsensitiveOption);
    if (kPwdArgRx.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 禁止包含明文密码参数")).arg(label).toStdString());
    }
    return trimmed;
}

QString shellQuoteSingle(const QString &value) {
    static const QRegularExpression kSafeBare(QStringLiteral("^[A-Za-z0-9_@./:=+-]+$"));
    if (kSafeBare.match(value).hasMatch())
        return value;
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QHash<QString, int> buildColumnMap(const QStringList &columns) {
    QHash<QString, int> map;
    for (int i = 0; i < int(columns.size()); ++i) {
        map.insert(columns.at(i).trimmed().toLower(), i);
    }
    return map;
}

int colIndex(const QHash<QString, int> &map, const QStringList &candidates, int fallback) {
    for (int i = 0; i < int(candidates.size()); ++i) {
        const auto it = map.constFind(candidates.at(i).toLower());
        if (it != map.constEnd())
            return it.value();
    }
    return fallback;
}

QString cellText(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString().trimmed();
}

qint64 cellInt64(const QVector<QVariant> &row, int index, qint64 fallback = 0) {
    if (index < 0 || index >= int(row.size()))
        return fallback;
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    const double d = v.toDouble(&ok);
    return ok ? static_cast<qint64>(d) : fallback;
}

double cellDouble(const QVector<QVariant> &row, int index, double fallback = 0.0) {
    if (index < 0 || index >= int(row.size()))
        return fallback;
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const double d = v.toDouble(&ok);
    return ok ? d : fallback;
}

int clampLimit(int limit, int minVal = 1, int maxVal = 500) {
    if (limit < minVal)
        return minVal;
    if (limit > maxVal)
        return maxVal;
    return limit;
}

void ensureNotCancelled(const Cancellation &cancel) {
    if (cancel && cancel->load()) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
}

QueryResult runBoundedMysqlQuery(const ConnectionProfile &profile,
                                 const QString &sql,
                                 const Cancellation &cancel) {
    ensureNotCancelled(cancel);
    auto db = connectDatabase(profile);
    if (!db) {
        throw std::runtime_error(trText(QStringLiteral("无法建立 MySQL 数据库连接")).toStdString());
    }
    const Cancellation token = cancel ? cancel : cancellation();
    ensureNotCancelled(token);
    QueryResult res = db->execute(sql, kMysqlDbaLimits, token);
    if (res.cancelled) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
    if (!res.error.isEmpty()) {
        throw std::runtime_error(res.error.toStdString());
    }
    return res;
}

} // namespace

// ---------------------------------------------------------------------------
// Identifier & literal helpers
// ---------------------------------------------------------------------------

QString quoteMysqlIdentifier(const QString &name) {
    QString validated = validateIdentifier(name, trText(QStringLiteral("标识符")));
    validated.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QLatin1Char('`') + validated + QLatin1Char('`');
}

QString quoteMysqlQualifiedTable(const QString &schemaName, const QString &tableName) {
    return quoteMysqlIdentifier(schemaName) + QLatin1Char('.') + quoteMysqlIdentifier(tableName);
}

QString quoteMysqlStringLiteral(const QString &value) {
    if (value.contains(QChar(0)) || value.contains(QLatin1Char('\n')) || value.contains(QLatin1Char('\r'))) {
        throw std::runtime_error(
            trText(QStringLiteral("字符串字面量包含非法控制字符")).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

// ---------------------------------------------------------------------------
// 1. Slow SQL Digests & Processlist
// ---------------------------------------------------------------------------

QString buildMysqlTopDigestsSql(const QString &schemaFilter, int limit, const QString &sortBy) {
    const int safeLimit = clampLimit(limit, 1, 500);
    const QString key = sortBy.trimmed().toLower();
    QString orderExpr = QStringLiteral("AVG_TIMER_WAIT DESC");
    if (key == QLatin1String("max_time")) {
        orderExpr = QStringLiteral("MAX_TIMER_WAIT DESC");
    } else if (key == QLatin1String("count")) {
        orderExpr = QStringLiteral("COUNT_STAR DESC");
    } else if (key == QLatin1String("rows_examined")) {
        orderExpr = QStringLiteral("SUM_ROWS_EXAMINED DESC");
    } else if (key == QLatin1String("no_index")) {
        orderExpr = QStringLiteral("SUM_NO_INDEX_USED DESC, AVG_TIMER_WAIT DESC");
    }

    QString whereClause;
    const QString schemaTrimmed = schemaFilter.trimmed();
    if (!schemaTrimmed.isEmpty()) {
        validateIdentifier(schemaTrimmed, trText(QStringLiteral("数据库名")));
        whereClause = QStringLiteral("WHERE SCHEMA_NAME = %1\n").arg(quoteMysqlStringLiteral(schemaTrimmed));
    }

    return QStringLiteral(
               "SELECT SCHEMA_NAME, DIGEST_TEXT, COUNT_STAR, "
               "ROUND(AVG_TIMER_WAIT / 1000000000, 3) AS avg_timer_wait_ms, "
               "ROUND(MAX_TIMER_WAIT / 1000000000, 3) AS max_timer_wait_ms, "
               "SUM_ROWS_EXAMINED, SUM_ROWS_SENT, SUM_NO_INDEX_USED\n"
               "FROM performance_schema.events_statements_summary_by_digest\n"
               "%1"
               "ORDER BY %2\n"
               "LIMIT %3;")
        .arg(whereClause, orderExpr)
        .arg(safeLimit);
}

QVector<MysqlDigestEntry> parseMysqlTopDigests(const QueryResult &result) {
    const auto map = buildColumnMap(result.columns);
    const int cSchema = colIndex(map, QStringList{QStringLiteral("schema_name")}, 0);
    const int cDigest = colIndex(map, QStringList{QStringLiteral("digest_text")}, 1);
    const int cCount = colIndex(map, QStringList{QStringLiteral("count_star")}, 2);
    const int cAvg = colIndex(map, QStringList{QStringLiteral("avg_timer_wait_ms"), QStringLiteral("avg_timer_wait")}, 3);
    const int cMax = colIndex(map, QStringList{QStringLiteral("max_timer_wait_ms"), QStringLiteral("max_timer_wait")}, 4);
    const int cExam = colIndex(map, QStringList{QStringLiteral("sum_rows_examined")}, 5);
    const int cSent = colIndex(map, QStringList{QStringLiteral("sum_rows_sent")}, 6);
    const int cNoIdx = colIndex(map, QStringList{QStringLiteral("sum_no_index_used")}, 7);

    QVector<MysqlDigestEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        MysqlDigestEntry entry;
        entry.schemaName = cellText(row, cSchema);
        entry.digestText = cellText(row, cDigest);
        entry.countStar = cellInt64(row, cCount);
        entry.avgTimerWaitMs = cellDouble(row, cAvg);
        entry.maxTimerWaitMs = cellDouble(row, cMax);
        entry.sumRowsExamined = cellInt64(row, cExam);
        entry.sumRowsSent = cellInt64(row, cSent);
        entry.sumNoIndexUsed = cellInt64(row, cNoIdx);
        out.append(entry);
    }
    return out;
}

QString buildMysqlProcesslistSql() {
    return QStringLiteral("SHOW FULL PROCESSLIST;");
}

QVector<MysqlProcessEntry> parseMysqlProcesslist(const QueryResult &result) {
    const auto map = buildColumnMap(result.columns);
    const int cId = colIndex(map, QStringList{QStringLiteral("id")}, 0);
    const int cUser = colIndex(map, QStringList{QStringLiteral("user")}, 1);
    const int cHost = colIndex(map, QStringList{QStringLiteral("host")}, 2);
    const int cDb = colIndex(map, QStringList{QStringLiteral("db")}, 3);
    const int cCmd = colIndex(map, QStringList{QStringLiteral("command")}, 4);
    const int cTime = colIndex(map, QStringList{QStringLiteral("time")}, 5);
    const int cState = colIndex(map, QStringList{QStringLiteral("state")}, 6);
    const int cInfo = colIndex(map, QStringList{QStringLiteral("info")}, 7);

    QVector<MysqlProcessEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        MysqlProcessEntry entry;
        entry.id = cellInt64(row, cId);
        entry.user = cellText(row, cUser);
        entry.host = cellText(row, cHost);
        entry.db = cellText(row, cDb);
        entry.command = cellText(row, cCmd);
        entry.timeSec = cellInt64(row, cTime);
        entry.state = cellText(row, cState);
        entry.info = cellText(row, cInfo);
        out.append(entry);
    }
    return out;
}

QString buildMysqlKillSql(qint64 processId, bool killQueryOnly) {
    if (processId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("会话 ID 必须为正整数")).toStdString());
    }
    if (killQueryOnly) {
        return QStringLiteral("KILL QUERY %1;").arg(processId);
    }
    return QStringLiteral("KILL %1;").arg(processId);
}

// ---------------------------------------------------------------------------
// 2. InnoDB Lock Waits & Engine Status
// ---------------------------------------------------------------------------

QString buildMysqlLockWaitsSql() {
    return QStringLiteral(
        "SELECT "
        "r.ENGINE_TRANSACTION_ID AS waiting_trx_id, "
        "rt.PROCESSLIST_ID AS waiting_thread_id, "
        "rt.PROCESSLIST_INFO AS waiting_query, "
        "b.ENGINE_TRANSACTION_ID AS blocking_trx_id, "
        "bt.PROCESSLIST_ID AS blocking_thread_id, "
        "bt.PROCESSLIST_INFO AS blocking_query, "
        "r.OBJECT_SCHEMA AS object_schema, "
        "r.OBJECT_NAME AS object_name, "
        "r.LOCK_TYPE AS lock_type, "
        "r.LOCK_MODE AS lock_mode, "
        "COALESCE(rt.PROCESSLIST_TIME, 0) AS wait_seconds\n"
        "FROM performance_schema.data_lock_waits w\n"
        "INNER JOIN performance_schema.data_locks r ON r.ENGINE_LOCK_ID = w.REQUESTING_ENGINE_LOCK_ID\n"
        "INNER JOIN performance_schema.data_locks b ON b.ENGINE_LOCK_ID = w.BLOCKING_ENGINE_LOCK_ID\n"
        "LEFT JOIN performance_schema.threads rt ON rt.THREAD_ID = w.REQUESTING_THREAD_ID\n"
        "LEFT JOIN performance_schema.threads bt ON bt.THREAD_ID = w.BLOCKING_THREAD_ID\n"
        "ORDER BY wait_seconds DESC\n"
        "LIMIT 200;");
}

QVector<MysqlLockWaitEntry> parseMysqlLockWaits(const QueryResult &result) {
    const auto map = buildColumnMap(result.columns);
    const int cWTrx = colIndex(map, QStringList{QStringLiteral("waiting_trx_id")}, 0);
    const int cWThr = colIndex(map, QStringList{QStringLiteral("waiting_thread_id")}, 1);
    const int cWQry = colIndex(map, QStringList{QStringLiteral("waiting_query")}, 2);
    const int cBTrx = colIndex(map, QStringList{QStringLiteral("blocking_trx_id")}, 3);
    const int cBThr = colIndex(map, QStringList{QStringLiteral("blocking_thread_id")}, 4);
    const int cBQry = colIndex(map, QStringList{QStringLiteral("blocking_query")}, 5);
    const int cSchema = colIndex(map, QStringList{QStringLiteral("object_schema")}, 6);
    const int cObj = colIndex(map, QStringList{QStringLiteral("object_name")}, 7);
    const int cType = colIndex(map, QStringList{QStringLiteral("lock_type")}, 8);
    const int cMode = colIndex(map, QStringList{QStringLiteral("lock_mode")}, 9);
    const int cSec = colIndex(map, QStringList{QStringLiteral("wait_seconds")}, 10);

    QVector<MysqlLockWaitEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        MysqlLockWaitEntry e;
        e.waitingTrxId = cellText(row, cWTrx);
        e.waitingThreadId = cellText(row, cWThr);
        e.waitingQuery = cellText(row, cWQry);
        e.blockingTrxId = cellText(row, cBTrx);
        e.blockingThreadId = cellText(row, cBThr);
        e.blockingQuery = cellText(row, cBQry);
        e.objectSchema = cellText(row, cSchema);
        e.objectName = cellText(row, cObj);
        e.lockType = cellText(row, cType);
        e.lockMode = cellText(row, cMode);
        e.waitSeconds = cellDouble(row, cSec);
        out.append(e);
    }
    return out;
}

QString buildMysqlInnoDbStatusSql() {
    return QStringLiteral("SHOW ENGINE INNODB STATUS;");
}

MysqlInnoDbStatusSummary parseInnoDbStatus(const QString &rawStatus) {
    MysqlInnoDbStatusSummary summary;
    const QString text = rawStatus.trimmed();
    if (text.isEmpty()) {
        summary.error = trText(QStringLiteral("InnoDB 状态文本为空"));
        return summary;
    }

    bool matchedAny = false;

    static const QRegularExpression kHitRateRx(
        QStringLiteral("Buffer pool hit rate\\s+(\\d+)\\s*/\\s*(\\d+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto hitMatch = kHitRateRx.match(text);
    if (hitMatch.hasMatch()) {
        const double num = hitMatch.captured(1).toDouble();
        const double den = hitMatch.captured(2).toDouble();
        if (den > 0.0) {
            summary.bufferPoolHitRatePct = (num * 100.0) / den;
            matchedAny = true;
        }
    }

    static const QRegularExpression kTotalPagesRx(
        QStringLiteral("Buffer pool size\\s+(\\d+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto totalMatch = kTotalPagesRx.match(text);
    if (totalMatch.hasMatch()) {
        summary.bufferPoolTotalPages = totalMatch.captured(1).toLongLong();
        matchedAny = true;
    }

    static const QRegularExpression kFreePagesRx(
        QStringLiteral("Free buffers\\s+(\\d+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto freeMatch = kFreePagesRx.match(text);
    if (freeMatch.hasMatch()) {
        summary.bufferPoolFreePages = freeMatch.captured(1).toLongLong();
        matchedAny = true;
    }

    static const QRegularExpression kHistoryRx(
        QStringLiteral("History list length\\s+(\\d+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto histMatch = kHistoryRx.match(text);
    if (histMatch.hasMatch()) {
        summary.historyListLength = histMatch.captured(1).toLongLong();
        matchedAny = true;
    }

    static const QRegularExpression kTrxLineRx(
        QStringLiteral("^---TRANSACTION\\s+[^\\n]*$"),
        QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
    auto trxIt = kTrxLineRx.globalMatch(text);
    while (trxIt.hasNext()) {
        const auto m = trxIt.next();
        const QString line = m.captured(0);
        ++summary.totalTransactionCount;
        if (line.contains(QStringLiteral("ACTIVE"), Qt::CaseInsensitive)) {
            ++summary.activeTransactionCount;
        }
        matchedAny = true;
    }

    static const QRegularExpression kDeadlockHeaderRx(
        QStringLiteral("LATEST DETECTED DEADLOCK\\s*\\n-+\\s*\\n"),
        QRegularExpression::CaseInsensitiveOption);
    const auto dlMatch = kDeadlockHeaderRx.match(text);
    if (dlMatch.hasMatch()) {
        const int startPos = dlMatch.capturedEnd();
        static const QRegularExpression kNextSectionRx(
            QStringLiteral("\\n-{8,}\\s*\\n[A-Z ]+\\n-{8,}"));
        const auto nextMatch = kNextSectionRx.match(text, startPos);
        const int endPos = nextMatch.hasMatch() ? nextMatch.capturedStart() : int(text.size());
        summary.deadlockSnippet = text.mid(startPos, endPos - startPos).trimmed();
        matchedAny = true;
    }

    if (text.contains(QStringLiteral("INNODB"), Qt::CaseInsensitive))
        matchedAny = true;

    summary.valid = matchedAny;
    if (!summary.valid) {
        summary.error = trText(QStringLiteral("未识别到有效的 InnoDB 状态段"));
    }
    return summary;
}

// ---------------------------------------------------------------------------
// 3. Replication, Group Replication, Galera & Binlog
// ---------------------------------------------------------------------------

QString buildMysqlReplicaStatusSql(bool useReplicaSyntax, const QString &channelName) {
    const QString base = useReplicaSyntax ? QStringLiteral("SHOW REPLICA STATUS")
                                          : QStringLiteral("SHOW SLAVE STATUS");
    const QString ch = channelName.trimmed();
    if (ch.isEmpty()) {
        return base + QLatin1Char(';');
    }
    validateIdentifier(ch, trText(QStringLiteral("复制通道名")));
    return QStringLiteral("%1 FOR CHANNEL %2;").arg(base, quoteMysqlStringLiteral(ch));
}

QVector<MysqlReplicaStatusEntry> parseMysqlReplicaStatus(const QueryResult &result) {
    const auto map = buildColumnMap(result.columns);
    const int cChannel = colIndex(map, QStringList{QStringLiteral("channel_name")}, -1);
    const int cIo = colIndex(map, QStringList{QStringLiteral("replica_io_running"), QStringLiteral("slave_io_running")}, -1);
    const int cSql = colIndex(map, QStringList{QStringLiteral("replica_sql_running"), QStringLiteral("slave_sql_running")}, -1);
    const int cHost = colIndex(map, QStringList{QStringLiteral("source_host"), QStringLiteral("master_host")}, -1);
    const int cFile = colIndex(map, QStringList{QStringLiteral("source_log_file"), QStringLiteral("master_log_file")}, -1);
    const int cPos = colIndex(map, QStringList{QStringLiteral("read_source_log_pos"), QStringLiteral("read_master_log_pos")}, -1);
    const int cBehind = colIndex(map, QStringList{QStringLiteral("seconds_behind_source"), QStringLiteral("seconds_behind_master")}, -1);
    const int cErr = colIndex(map, QStringList{QStringLiteral("last_error"), QStringLiteral("last_sql_error"), QStringLiteral("last_io_error")}, -1);

    QVector<MysqlReplicaStatusEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        MysqlReplicaStatusEntry e;
        e.channelName = cellText(row, cChannel);
        e.ioRunning = cellText(row, cIo);
        e.sqlRunning = cellText(row, cSql);
        e.sourceHost = cellText(row, cHost);
        e.sourceLogFile = cellText(row, cFile);
        e.readSourceLogPos = cellText(row, cPos);
        e.secondsBehind = cellInt64(row, cBehind, -1);
        e.lastError = cellText(row, cErr);
        out.append(e);
    }
    return out;
}

QString buildMysqlGroupMembersSql() {
    return QStringLiteral(
        "SELECT CHANNEL_NAME, MEMBER_ID, MEMBER_HOST, MEMBER_PORT, "
        "MEMBER_STATE, MEMBER_ROLE, MEMBER_VERSION\n"
        "FROM performance_schema.replication_group_members\n"
        "ORDER BY MEMBER_ROLE, MEMBER_HOST;");
}

QVector<MysqlGroupMemberEntry> parseMysqlGroupMembers(const QueryResult &result) {
    const auto map = buildColumnMap(result.columns);
    const int cCh = colIndex(map, QStringList{QStringLiteral("channel_name")}, 0);
    const int cId = colIndex(map, QStringList{QStringLiteral("member_id")}, 1);
    const int cHost = colIndex(map, QStringList{QStringLiteral("member_host")}, 2);
    const int cPort = colIndex(map, QStringList{QStringLiteral("member_port")}, 3);
    const int cState = colIndex(map, QStringList{QStringLiteral("member_state")}, 4);
    const int cRole = colIndex(map, QStringList{QStringLiteral("member_role")}, 5);
    const int cVer = colIndex(map, QStringList{QStringLiteral("member_version")}, 6);

    QVector<MysqlGroupMemberEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        MysqlGroupMemberEntry e;
        e.channelName = cellText(row, cCh);
        e.memberId = cellText(row, cId);
        e.memberHost = cellText(row, cHost);
        e.memberPort = static_cast<int>(cellInt64(row, cPort));
        e.memberState = cellText(row, cState);
        e.memberRole = cellText(row, cRole);
        e.memberVersion = cellText(row, cVer);
        out.append(e);
    }
    return out;
}

QString buildMysqlWsrepStatusSql() {
    return QStringLiteral("SHOW GLOBAL STATUS LIKE 'wsrep_%';");
}

QVector<MysqlWsrepStatusEntry> parseMysqlWsrepStatus(const QueryResult &result) {
    const auto map = buildColumnMap(result.columns);
    const int cName = colIndex(map, QStringList{QStringLiteral("variable_name")}, 0);
    const int cVal = colIndex(map, QStringList{QStringLiteral("value")}, 1);

    QVector<MysqlWsrepStatusEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        MysqlWsrepStatusEntry e;
        e.name = cellText(row, cName);
        e.value = cellText(row, cVal);
        out.append(e);
    }
    return out;
}

QString buildMysqlBinaryLogsSql() {
    return QStringLiteral("SHOW BINARY LOGS;");
}

QVector<MysqlBinlogEntry> parseMysqlBinaryLogs(const QueryResult &result) {
    const auto map = buildColumnMap(result.columns);
    const int cLog = colIndex(map, QStringList{QStringLiteral("log_name")}, 0);
    const int cSize = colIndex(map, QStringList{QStringLiteral("file_size")}, 1);
    const int cEnc = colIndex(map, QStringList{QStringLiteral("encrypted")}, 2);

    QVector<MysqlBinlogEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        MysqlBinlogEntry e;
        e.logName = cellText(row, cLog);
        e.fileSize = cellInt64(row, cSize);
        e.encrypted = cellText(row, cEnc);
        out.append(e);
    }
    return out;
}

QString buildMysqlGtidStatusSql(bool isMariaDb) {
    if (isMariaDb) {
        return QStringLiteral("SELECT @@gtid_current_pos AS gtid_current_pos, @@gtid_binlog_pos AS gtid_executed;");
    }
    return QStringLiteral("SELECT @@gtid_mode AS gtid_mode, @@gtid_executed AS gtid_executed;");
}

MysqlGtidInfo parseMysqlGtidStatus(const QueryResult &result, bool isMariaDb) {
    MysqlGtidInfo info;
    if (result.rows.isEmpty())
        return info;
    const auto map = buildColumnMap(result.columns);
    const auto &row = result.rows.at(0);
    if (isMariaDb) {
        info.gtidCurrentPos = cellText(row, colIndex(map, QStringList{QStringLiteral("gtid_current_pos")}, 0));
        info.gtidExecuted = cellText(row, colIndex(map, QStringList{QStringLiteral("gtid_executed"), QStringLiteral("gtid_binlog_pos")}, 1));
    } else {
        info.gtidMode = cellText(row, colIndex(map, QStringList{QStringLiteral("gtid_mode")}, 0));
        info.gtidExecuted = cellText(row, colIndex(map, QStringList{QStringLiteral("gtid_executed")}, 1));
    }
    return info;
}

// ---------------------------------------------------------------------------
// 4. Table Fragmentation & Redacted Backup CLI Wizard
// ---------------------------------------------------------------------------

QString buildMysqlTableFragSql(const QString &schemaFilter,
                               double minFragPercent,
                               qint64 minDataFreeBytes,
                               int limit) {
    if (minFragPercent < 0.0 || minFragPercent > 100.0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小碎片率必须在 0 到 100 之间")).toStdString());
    }
    const qint64 safeFree = minDataFreeBytes < 0 ? 0 : minDataFreeBytes;
    const int safeLimit = clampLimit(limit, 1, 500);

    QString schemaCond = QStringLiteral("TABLE_SCHEMA NOT IN ('mysql','information_schema','performance_schema','sys')");
    const QString sTrimmed = schemaFilter.trimmed();
    if (!sTrimmed.isEmpty()) {
        validateIdentifier(sTrimmed, trText(QStringLiteral("数据库名")));
        schemaCond = QStringLiteral("TABLE_SCHEMA = %1").arg(quoteMysqlStringLiteral(sTrimmed));
    }

    return QStringLiteral(
               "SELECT TABLE_SCHEMA, TABLE_NAME, ENGINE, TABLE_ROWS, "
               "DATA_LENGTH, INDEX_LENGTH, DATA_FREE, "
               "ROUND(DATA_FREE * 100.0 / NULLIF(DATA_LENGTH + INDEX_LENGTH + DATA_FREE, 0), 2) AS frag_pct\n"
               "FROM information_schema.TABLES\n"
               "WHERE %1\n"
               "  AND TABLE_TYPE = 'BASE TABLE'\n"
               "  AND DATA_FREE >= %2\n"
               "  AND (DATA_FREE * 100.0 / NULLIF(DATA_LENGTH + INDEX_LENGTH + DATA_FREE, 0)) >= %3\n"
               "ORDER BY DATA_FREE DESC\n"
               "LIMIT %4;")
        .arg(schemaCond)
        .arg(safeFree)
        .arg(QString::number(minFragPercent, 'f', 2))
        .arg(safeLimit);
}

QVector<MysqlTableFragEntry> parseMysqlTableFrag(const QueryResult &result) {
    const auto map = buildColumnMap(result.columns);
    const int cSchema = colIndex(map, QStringList{QStringLiteral("table_schema")}, 0);
    const int cName = colIndex(map, QStringList{QStringLiteral("table_name")}, 1);
    const int cEng = colIndex(map, QStringList{QStringLiteral("engine")}, 2);
    const int cRows = colIndex(map, QStringList{QStringLiteral("table_rows")}, 3);
    const int cData = colIndex(map, QStringList{QStringLiteral("data_length")}, 4);
    const int cIdx = colIndex(map, QStringList{QStringLiteral("index_length")}, 5);
    const int cFree = colIndex(map, QStringList{QStringLiteral("data_free")}, 6);
    const int cPct = colIndex(map, QStringList{QStringLiteral("frag_pct")}, 7);

    QVector<MysqlTableFragEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        MysqlTableFragEntry e;
        e.tableSchema = cellText(row, cSchema);
        e.tableName = cellText(row, cName);
        e.engine = cellText(row, cEng);
        e.tableRows = cellInt64(row, cRows);
        e.dataLength = cellInt64(row, cData);
        e.indexLength = cellInt64(row, cIdx);
        e.dataFree = cellInt64(row, cFree);
        e.fragPercent = cellDouble(row, cPct);
        if (e.fragPercent <= 0.0 && e.dataFree > 0) {
            const double denom = double(e.dataLength + e.indexLength + e.dataFree);
            if (denom > 0.0)
                e.fragPercent = (double(e.dataFree) * 100.0) / denom;
        }
        out.append(e);
    }
    return out;
}

QString buildMysqlOptimizeTableSql(const QString &schemaName, const QString &tableName) {
    return QStringLiteral("OPTIMIZE TABLE %1;").arg(quoteMysqlQualifiedTable(schemaName, tableName));
}

QString buildMysqlAnalyzeTableSql(const QString &schemaName, const QString &tableName) {
    return QStringLiteral("ANALYZE TABLE %1;").arg(quoteMysqlQualifiedTable(schemaName, tableName));
}

QString buildMysqlBackupCliCommand(const MysqlBackupCliOptions &opt) {
    const QString host = validateCliArg(opt.host.isEmpty() ? QStringLiteral("127.0.0.1") : opt.host,
                                        trText(QStringLiteral("主机地址")));
    if (opt.port <= 0 || opt.port > 65535) {
        throw std::runtime_error(
            trText(QStringLiteral("端口号必须在 1 到 65535 之间")).toStdString());
    }
    const QString user = validateCliArg(opt.user.isEmpty() ? QStringLiteral("<USER>") : opt.user,
                                        trText(QStringLiteral("用户名")));
    const QString db = validateCliArg(opt.database, trText(QStringLiteral("数据库名")));
    if (!db.isEmpty())
        validateIdentifier(db, trText(QStringLiteral("数据库名")));

    const QString outPath = validateCliArg(opt.outputPath, trText(QStringLiteral("输出路径")));
    if (outPath.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("备份输出路径不能为空")).toStdString());
    }

    QString gtid = opt.setGtidPurged.trimmed().toUpper();
    if (gtid.isEmpty())
        gtid = QStringLiteral("OFF");
    if (gtid != QLatin1String("OFF") && gtid != QLatin1String("AUTO") &&
        gtid != QLatin1String("ON") && gtid != QLatin1String("COMMENTED")) {
        throw std::runtime_error(
            trText(QStringLiteral("无效的 set-gtid-purged 选项：%1")).arg(gtid).toStdString());
    }

    QStringList parts;
    if (opt.useMydumper) {
        parts.append(QStringLiteral("mydumper"));
        if (opt.useDefaultsExtraFile) {
            const QString defPath = validateCliArg(
                opt.defaultsExtraFilePath.isEmpty() ? QStringLiteral("~/.my.cnf") : opt.defaultsExtraFilePath,
                trText(QStringLiteral("配置文件路径")));
            parts.append(QStringLiteral("--defaults-extra-file=%1").arg(shellQuoteSingle(defPath)));
        }
        parts.append(QStringLiteral("-h %1").arg(shellQuoteSingle(host)));
        parts.append(QStringLiteral("-P %1").arg(opt.port));
        parts.append(QStringLiteral("-u %1").arg(shellQuoteSingle(user)));
        if (!opt.useDefaultsExtraFile) {
            parts.append(QStringLiteral("-p'<PASSWORD>'"));
        }
        if (!db.isEmpty()) {
            parts.append(QStringLiteral("-B %1").arg(shellQuoteSingle(db)));
        }
        if (!opt.tables.isEmpty()) {
            QStringList qualified;
            for (int i = 0; i < int(opt.tables.size()); ++i) {
                const QString tbl = validateIdentifier(opt.tables.at(i), trText(QStringLiteral("表名")));
                qualified.append(db.isEmpty() ? tbl : (db + QLatin1Char('.') + tbl));
            }
            parts.append(QStringLiteral("-T %1").arg(shellQuoteSingle(qualified.join(QLatin1Char(',')))));
        }
        const int threads = clampLimit(opt.threads, 1, 64);
        parts.append(QStringLiteral("-t %1").arg(threads));
        if (opt.routines)
            parts.append(QStringLiteral("-R"));
        if (opt.triggers)
            parts.append(QStringLiteral("-G"));
        if (opt.events)
            parts.append(QStringLiteral("-E"));
        if (opt.compress)
            parts.append(QStringLiteral("-c"));
        if (!opt.singleTransaction)
            parts.append(QStringLiteral("--no-locks"));
        parts.append(QStringLiteral("-o %1").arg(shellQuoteSingle(outPath)));
        return parts.join(QLatin1Char(' '));
    }

    // mysqldump
    parts.append(QStringLiteral("mysqldump"));
    if (opt.useDefaultsExtraFile) {
        const QString defPath = validateCliArg(
            opt.defaultsExtraFilePath.isEmpty() ? QStringLiteral("~/.my.cnf") : opt.defaultsExtraFilePath,
            trText(QStringLiteral("配置文件路径")));
        parts.append(QStringLiteral("--defaults-extra-file=%1").arg(shellQuoteSingle(defPath)));
    }
    parts.append(QStringLiteral("-h %1").arg(shellQuoteSingle(host)));
    parts.append(QStringLiteral("-P %1").arg(opt.port));
    parts.append(QStringLiteral("-u %1").arg(shellQuoteSingle(user)));
    if (!opt.useDefaultsExtraFile) {
        parts.append(QStringLiteral("-p'<PASSWORD>'"));
    }
    if (opt.singleTransaction)
        parts.append(QStringLiteral("--single-transaction"));
    if (opt.routines)
        parts.append(QStringLiteral("--routines"));
    if (opt.triggers)
        parts.append(QStringLiteral("--triggers"));
    if (opt.events)
        parts.append(QStringLiteral("--events"));
    parts.append(QStringLiteral("--set-gtid-purged=%1").arg(gtid));
    if (opt.compress)
        parts.append(QStringLiteral("--compress"));
    if (db.isEmpty()) {
        parts.append(QStringLiteral("--all-databases"));
    } else {
        parts.append(shellQuoteSingle(db));
        for (int i = 0; i < int(opt.tables.size()); ++i) {
            const QString tbl = validateIdentifier(opt.tables.at(i), trText(QStringLiteral("表名")));
            parts.append(shellQuoteSingle(tbl));
        }
    }
    parts.append(QStringLiteral("> %1").arg(shellQuoteSingle(outPath)));
    return parts.join(QLatin1Char(' '));
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Fetch Helpers
// ---------------------------------------------------------------------------

QueryResult executeMysqlDbaSql(const ConnectionProfile &profile,
                               const QString &sql,
                               const Cancellation &cancel) {
    return runBoundedMysqlQuery(profile, sql, cancel);
}

QVector<MysqlDigestEntry> fetchMysqlTopDigests(const ConnectionProfile &profile,
                                               const QString &schemaFilter,
                                               int limit,
                                               const QString &sortBy,
                                               const Cancellation &cancel) {
    return parseMysqlTopDigests(
        runBoundedMysqlQuery(profile, buildMysqlTopDigestsSql(schemaFilter, limit, sortBy), cancel));
}

QVector<MysqlProcessEntry> fetchMysqlProcesslist(const ConnectionProfile &profile,
                                                 const Cancellation &cancel) {
    return parseMysqlProcesslist(runBoundedMysqlQuery(profile, buildMysqlProcesslistSql(), cancel));
}

QVector<MysqlLockWaitEntry> fetchMysqlLockWaits(const ConnectionProfile &profile,
                                                const Cancellation &cancel) {
    return parseMysqlLockWaits(runBoundedMysqlQuery(profile, buildMysqlLockWaitsSql(), cancel));
}

MysqlInnoDbStatusSummary fetchMysqlInnoDbStatus(const ConnectionProfile &profile,
                                                QString *rawOut,
                                                const Cancellation &cancel) {
    const QueryResult res = runBoundedMysqlQuery(profile, buildMysqlInnoDbStatusSql(), cancel);
    QString statusText;
    if (!res.rows.isEmpty()) {
        const auto map = buildColumnMap(res.columns);
        const int cStatus = colIndex(map, QStringList{QStringLiteral("status")}, 2);
        statusText = cellText(res.rows.at(0), cStatus);
    }
    if (rawOut)
        *rawOut = statusText;
    return parseInnoDbStatus(statusText);
}

QVector<MysqlReplicaStatusEntry> fetchMysqlReplicaStatus(const ConnectionProfile &profile,
                                                         bool useReplicaSyntax,
                                                         const QString &channelName,
                                                         const Cancellation &cancel) {
    return parseMysqlReplicaStatus(
        runBoundedMysqlQuery(profile, buildMysqlReplicaStatusSql(useReplicaSyntax, channelName), cancel));
}

QVector<MysqlGroupMemberEntry> fetchMysqlGroupMembers(const ConnectionProfile &profile,
                                                      const Cancellation &cancel) {
    return parseMysqlGroupMembers(runBoundedMysqlQuery(profile, buildMysqlGroupMembersSql(), cancel));
}

QVector<MysqlWsrepStatusEntry> fetchMysqlWsrepStatus(const ConnectionProfile &profile,
                                                     const Cancellation &cancel) {
    return parseMysqlWsrepStatus(runBoundedMysqlQuery(profile, buildMysqlWsrepStatusSql(), cancel));
}

QVector<MysqlBinlogEntry> fetchMysqlBinaryLogs(const ConnectionProfile &profile,
                                               const Cancellation &cancel) {
    return parseMysqlBinaryLogs(runBoundedMysqlQuery(profile, buildMysqlBinaryLogsSql(), cancel));
}

MysqlGtidInfo fetchMysqlGtidStatus(const ConnectionProfile &profile,
                                   bool isMariaDb,
                                   const Cancellation &cancel) {
    return parseMysqlGtidStatus(
        runBoundedMysqlQuery(profile, buildMysqlGtidStatusSql(isMariaDb), cancel), isMariaDb);
}

QVector<MysqlTableFragEntry> fetchMysqlTableFrag(const ConnectionProfile &profile,
                                                 const QString &schemaFilter,
                                                 double minFragPercent,
                                                 qint64 minDataFreeBytes,
                                                 int limit,
                                                 const Cancellation &cancel) {
    return parseMysqlTableFrag(
        runBoundedMysqlQuery(profile,
                             buildMysqlTableFragSql(schemaFilter, minFragPercent, minDataFreeBytes, limit),
                             cancel));
}

} // namespace quesail
