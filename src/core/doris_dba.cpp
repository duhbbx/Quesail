// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/doris_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxIdentifierLength = 128;

bool containsControlChars(const QString &text, bool allowNewlines = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

void ensureValidSingleLine(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

QString quoteStringLiteral(const QString &value, const QString &label) {
    ensureValidSingleLine(value, label, false);
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &candidate = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).trimmed().compare(candidate, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    return row.at(index);
}

QString stringCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString();
}

qint64 int64Cell(const QVector<QVariant> &row, int index, qint64 fallback = 0) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d))
        return static_cast<qint64>(d);
    return fallback;
}

int intCell(const QVector<QVariant> &row, int index, int fallback = 0) {
    return static_cast<int>(int64Cell(row, index, fallback));
}

double percentCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0.0;
    bool ok = false;
    const double direct = v.toDouble(&ok);
    if (ok && std::isfinite(direct))
        return direct;
    QString text = v.toString().trimmed();
    if (text.endsWith(QLatin1Char('%')))
        text.chop(1);
    text = text.trimmed();
    const double parsed = text.toDouble(&ok);
    if (ok && std::isfinite(parsed))
        return parsed;
    return 0.0;
}

bool boolCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n != 0;
    const QString s = v.toString().trimmed().toLower();
    return s == QLatin1String("true") || s == QLatin1String("yes") ||
           s == QLatin1String("1") || s == QLatin1String("on");
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QString buildRoutineLoadForClause(const QString &dbName, const QString &jobName) {
    return formatDorisQualifiedName(dbName, jobName, trText(QStringLiteral("Routine Load 作业名")));
}

QString buildOptionalPartitionClause(const QStringList &partitions) {
    QStringList quoted;
    for (int i = 0; i < int(partitions.size()); ++i) {
        const QString p = partitions.at(i).trimmed();
        if (p.isEmpty())
            continue;
        quoted.append(quoteDorisIdentifier(p, trText(QStringLiteral("分区名"))));
    }
    if (quoted.isEmpty())
        return {};
    return QStringLiteral(" PARTITION (%1)").arg(quoted.join(QStringLiteral(", ")));
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Helpers & Identifier Validation / Quoting
// ---------------------------------------------------------------------------

bool isStarRocksDatabase(DatabaseKind kind) {
    return kind == DatabaseKind::StarRocks;
}

QString dorisEngineDisplayName(DatabaseKind kind) {
    if (kind == DatabaseKind::StarRocks)
        return QStringLiteral("StarRocks");
    if (kind == DatabaseKind::SelectDb)
        return QStringLiteral("SelectDB");
    return QStringLiteral("Doris");
}

QString quoteDorisIdentifier(const QString &identifier, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    ensureValidSingleLine(identifier, fieldLabel, true);
    QString trimmed = identifier.trimmed();
    if (int(trimmed.size()) > kMaxIdentifierLength) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过 128 个字符限制")).arg(fieldLabel).toStdString());
    }
    trimmed.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QLatin1Char('`') + trimmed + QLatin1Char('`');
}

QString formatDorisQualifiedName(const QString &dbName,
                                 const QString &objectName,
                                 const QString &objectLabel) {
    const QString obj = quoteDorisIdentifier(
        objectName, objectLabel.isEmpty() ? trText(QStringLiteral("表名")) : objectLabel);
    const QString dbTrimmed = dbName.trimmed();
    if (dbTrimmed.isEmpty())
        return obj;
    return quoteDorisIdentifier(dbTrimmed, trText(QStringLiteral("数据库名称"))) +
           QLatin1Char('.') + obj;
}

// ---------------------------------------------------------------------------
// 1. Cluster Nodes & Disks (FE / BE / Compute Nodes / Broker)
// ---------------------------------------------------------------------------

QString buildDorisShowFrontendsSql() {
    return QStringLiteral("SHOW FRONTENDS;");
}

QVector<DorisFrontendInfo> parseDorisFrontends(const QueryResult &result) {
    QVector<DorisFrontendInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host"), QStringLiteral("ip")});
    const int iEdit = findColumnIndex(result, QStringList{QStringLiteral("editlogport")});
    const int iHttp = findColumnIndex(result, QStringList{QStringLiteral("httpport")});
    const int iQuery = findColumnIndex(result, QStringList{QStringLiteral("queryport")});
    const int iRpc = findColumnIndex(result, QStringList{QStringLiteral("rpcport")});
    const int iRole = findColumnIndex(result, QStringList{QStringLiteral("role")});
    const int iMaster = findColumnIndex(result, QStringList{QStringLiteral("ismaster")});
    const int iAlive = findColumnIndex(result, QStringList{QStringLiteral("alive")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("laststarttime")});
    const int iBeat = findColumnIndex(result, QStringList{QStringLiteral("lastheartbeat")});
    const int iVersion = findColumnIndex(result, QStringList{QStringLiteral("version")});
    const int iErr = findColumnIndex(result, QStringList{QStringLiteral("errmsg")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisFrontendInfo info;
        info.name = stringCell(row, iName);
        info.host = stringCell(row, iHost);
        info.editLogPort = intCell(row, iEdit);
        info.httpPort = intCell(row, iHttp);
        info.queryPort = intCell(row, iQuery);
        info.rpcPort = intCell(row, iRpc);
        info.role = stringCell(row, iRole);
        info.isMaster = boolCell(row, iMaster);
        info.alive = boolCell(row, iAlive);
        info.lastStartTime = stringCell(row, iStart);
        info.lastHeartbeat = stringCell(row, iBeat);
        info.version = stringCell(row, iVersion);
        info.errMsg = stringCell(row, iErr);
        out.append(info);
    }
    return out;
}

QString buildDorisDbaShowBackendsSql() {
    return QStringLiteral("SHOW BACKENDS;");
}

QVector<DorisBackendInfo> parseDorisDbaBackends(const QueryResult &result) {
    QVector<DorisBackendInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("backendid"), QStringLiteral("id")});
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host"), QStringLiteral("ip")});
    const int iBeatPort = findColumnIndex(result, QStringList{QStringLiteral("heartbeatport")});
    const int iBePort = findColumnIndex(result, QStringList{QStringLiteral("beport")});
    const int iHttpPort = findColumnIndex(result, QStringList{QStringLiteral("httpport")});
    const int iBrpcPort = findColumnIndex(result, QStringList{QStringLiteral("brpcport")});
    const int iAlive = findColumnIndex(result, QStringList{QStringLiteral("alive")});
    const int iDecomm = findColumnIndex(result, QStringList{QStringLiteral("systemdecommissioned")});
    const int iTablets = findColumnIndex(result, QStringList{QStringLiteral("tabletnum")});
    const int iUsed = findColumnIndex(result, QStringList{QStringLiteral("datausedcapacity")});
    const int iAvail = findColumnIndex(result, QStringList{QStringLiteral("availcapacity")});
    const int iTotal = findColumnIndex(result, QStringList{QStringLiteral("totalcapacity")});
    const int iUsedPct = findColumnIndex(result, QStringList{QStringLiteral("usedpct")});
    const int iMaxDiskPct = findColumnIndex(result, QStringList{QStringLiteral("maxdiskusedpct")});
    const int iTag = findColumnIndex(result, QStringList{QStringLiteral("tag")});
    const int iVersion = findColumnIndex(result, QStringList{QStringLiteral("version")});
    const int iBeat = findColumnIndex(result, QStringList{QStringLiteral("lastheartbeat")});
    const int iErr = findColumnIndex(result, QStringList{QStringLiteral("errmsg")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisBackendInfo info;
        info.backendId = int64Cell(row, iId);
        info.host = stringCell(row, iHost);
        info.heartbeatPort = intCell(row, iBeatPort);
        info.bePort = intCell(row, iBePort);
        info.httpPort = intCell(row, iHttpPort);
        info.brpcPort = intCell(row, iBrpcPort);
        info.alive = boolCell(row, iAlive);
        info.systemDecommissioned = boolCell(row, iDecomm);
        info.tabletNum = int64Cell(row, iTablets);
        info.dataUsedCapacity = stringCell(row, iUsed);
        info.availCapacity = stringCell(row, iAvail);
        info.totalCapacity = stringCell(row, iTotal);
        info.usedPct = percentCell(row, iUsedPct);
        info.maxDiskUsedPct = percentCell(row, iMaxDiskPct);
        info.tag = stringCell(row, iTag);
        info.version = stringCell(row, iVersion);
        info.lastHeartbeat = stringCell(row, iBeat);
        info.errMsg = stringCell(row, iErr);
        out.append(info);
    }
    return out;
}

QString buildDorisShowComputeNodesSql() {
    return QStringLiteral("SHOW COMPUTE NODES;");
}

QVector<DorisComputeNodeInfo> parseDorisComputeNodes(const QueryResult &result) {
    QVector<DorisComputeNodeInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("computenodeid"), QStringLiteral("id")});
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host"), QStringLiteral("ip")});
    const int iBeatPort = findColumnIndex(result, QStringList{QStringLiteral("heartbeatport")});
    const int iBePort = findColumnIndex(result, QStringList{QStringLiteral("beport")});
    const int iHttpPort = findColumnIndex(result, QStringList{QStringLiteral("httpport")});
    const int iBrpcPort = findColumnIndex(result, QStringList{QStringLiteral("brpcport")});
    const int iAlive = findColumnIndex(result, QStringList{QStringLiteral("alive")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("laststarttime")});
    const int iBeat = findColumnIndex(result, QStringList{QStringLiteral("lastheartbeat")});
    const int iVersion = findColumnIndex(result, QStringList{QStringLiteral("version")});
    const int iTag = findColumnIndex(result, QStringList{QStringLiteral("tag")});
    const int iErr = findColumnIndex(result, QStringList{QStringLiteral("errmsg")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisComputeNodeInfo info;
        info.computeNodeId = int64Cell(row, iId);
        info.host = stringCell(row, iHost);
        info.heartbeatPort = intCell(row, iBeatPort);
        info.bePort = intCell(row, iBePort);
        info.httpPort = intCell(row, iHttpPort);
        info.brpcPort = intCell(row, iBrpcPort);
        info.alive = boolCell(row, iAlive);
        info.lastStartTime = stringCell(row, iStart);
        info.lastHeartbeat = stringCell(row, iBeat);
        info.version = stringCell(row, iVersion);
        info.tag = stringCell(row, iTag);
        info.errMsg = stringCell(row, iErr);
        out.append(info);
    }
    return out;
}

QString buildDorisShowBrokerSql() {
    return QStringLiteral("SHOW BROKER;");
}

QVector<DorisBrokerInfo> parseDorisBrokers(const QueryResult &result) {
    QVector<DorisBrokerInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host"), QStringLiteral("ip")});
    const int iPort = findColumnIndex(result, QStringList{QStringLiteral("port")});
    const int iAlive = findColumnIndex(result, QStringList{QStringLiteral("alive")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("laststarttime")});
    const int iBeat = findColumnIndex(result, QStringList{QStringLiteral("lastheartbeat")});
    const int iErr = findColumnIndex(result, QStringList{QStringLiteral("errmsg")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisBrokerInfo info;
        info.name = stringCell(row, iName);
        info.host = stringCell(row, iHost);
        info.port = intCell(row, iPort);
        info.alive = boolCell(row, iAlive);
        info.lastStartTime = stringCell(row, iStart);
        info.lastHeartbeat = stringCell(row, iBeat);
        info.errMsg = stringCell(row, iErr);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Load Job Monitoring
// ---------------------------------------------------------------------------

QString buildDorisShowLoadSql(const QString &dbName,
                              const QString &stateFilter,
                              const QString &labelContains,
                              int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    QString sql = QStringLiteral("SHOW LOAD");
    const QString dbTrimmed = dbName.trimmed();
    if (!dbTrimmed.isEmpty()) {
        sql += QStringLiteral(" FROM %1")
                   .arg(quoteDorisIdentifier(dbTrimmed, trText(QStringLiteral("数据库名称"))));
    }

    QStringList predicates;
    const QString stateUpper = stateFilter.trimmed().toUpper();
    if (!stateUpper.isEmpty() && stateUpper != QLatin1String("ALL")) {
        const QStringList allowed = QStringList{
            QStringLiteral("PENDING"), QStringLiteral("ETL"), QStringLiteral("LOADING"),
            QStringLiteral("FINISHED"), QStringLiteral("CANCELLED")
        };
        if (!allowed.contains(stateUpper)) {
            throw std::runtime_error(
                trText(QStringLiteral("不支持的导入状态过滤值：%1")).arg(stateFilter).toStdString());
        }
        predicates.append(QStringLiteral("STATE = '%1'").arg(stateUpper));
    }

    const QString labelTrimmed = labelContains.trimmed();
    if (!labelTrimmed.isEmpty()) {
        QString pattern = QLatin1Char('%') + labelTrimmed + QLatin1Char('%');
        predicates.append(QStringLiteral("LABEL LIKE %1")
                              .arg(quoteStringLiteral(pattern, trText(QStringLiteral("导入标签")))));
    }

    if (!predicates.isEmpty())
        sql += QStringLiteral(" WHERE ") + predicates.join(QStringLiteral(" AND "));
    sql += QStringLiteral(" ORDER BY CreateTime DESC LIMIT %1;").arg(boundedLimit);
    return sql;
}

QVector<DorisLoadJobInfo> parseDorisLoadJobs(const QueryResult &result) {
    QVector<DorisLoadJobInfo> out;
    const int iJobId = findColumnIndex(result, QStringList{QStringLiteral("jobid")});
    const int iLabel = findColumnIndex(result, QStringList{QStringLiteral("label")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iProgress = findColumnIndex(result, QStringList{QStringLiteral("progress")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iEtl = findColumnIndex(result, QStringList{QStringLiteral("etlinfo")});
    const int iTask = findColumnIndex(result, QStringList{QStringLiteral("taskinfo")});
    const int iErr = findColumnIndex(result, QStringList{QStringLiteral("errormsg")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("createtime")});
    const int iFinish = findColumnIndex(result, QStringList{QStringLiteral("loadfinishtime")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisLoadJobInfo job;
        job.jobId = stringCell(row, iJobId);
        job.label = stringCell(row, iLabel);
        job.state = stringCell(row, iState);
        job.progress = stringCell(row, iProgress);
        job.type = stringCell(row, iType);
        job.etlInfo = stringCell(row, iEtl);
        job.taskInfo = stringCell(row, iTask);
        job.errorMsg = stringCell(row, iErr);
        job.createTime = stringCell(row, iCreate);
        job.loadFinishTime = stringCell(row, iFinish);
        out.append(job);
    }
    return out;
}

QString buildDorisCancelLoadSql(const QString &dbName, const QString &label) {
    ensureValidSingleLine(label, trText(QStringLiteral("导入标签")), true);
    const QString labelLit = quoteStringLiteral(label.trimmed(), trText(QStringLiteral("导入标签")));
    const QString dbTrimmed = dbName.trimmed();
    if (dbTrimmed.isEmpty())
        return QStringLiteral("CANCEL LOAD WHERE LABEL = %1;").arg(labelLit);
    return QStringLiteral("CANCEL LOAD FROM %1 WHERE LABEL = %2;")
        .arg(quoteDorisIdentifier(dbTrimmed, trText(QStringLiteral("数据库名称"))), labelLit);
}

QString buildDorisShowRoutineLoadSql(const QString &dbName,
                                     const QString &jobName,
                                     bool includeAll) {
    QString sql = includeAll ? QStringLiteral("SHOW ALL ROUTINE LOAD")
                             : QStringLiteral("SHOW ROUTINE LOAD");
    const QString dbTrimmed = dbName.trimmed();
    const QString jobTrimmed = jobName.trimmed();
    if (!jobTrimmed.isEmpty()) {
        sql += QStringLiteral(" FOR %1").arg(buildRoutineLoadForClause(dbTrimmed, jobTrimmed));
    } else if (!dbTrimmed.isEmpty()) {
        sql += QStringLiteral(" FROM %1")
                   .arg(quoteDorisIdentifier(dbTrimmed, trText(QStringLiteral("数据库名称"))));
    }
    sql += QLatin1Char(';');
    return sql;
}

QVector<DorisRoutineLoadInfo> parseDorisRoutineLoads(const QueryResult &result) {
    QVector<DorisRoutineLoadInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("id")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("dbname")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("tablename")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iSrc = findColumnIndex(result, QStringList{QStringLiteral("datasourcetype")});
    const int iTasks = findColumnIndex(result, QStringList{QStringLiteral("currenttasknum")});
    const int iProg = findColumnIndex(result, QStringList{QStringLiteral("progress")});
    const int iReason = findColumnIndex(result, QStringList{QStringLiteral("reasonofstatechanged")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("createtime")});
    const int iPause = findColumnIndex(result, QStringList{QStringLiteral("pausetime")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisRoutineLoadInfo info;
        info.id = stringCell(row, iId);
        info.name = stringCell(row, iName);
        info.dbName = stringCell(row, iDb);
        info.tableName = stringCell(row, iTable);
        info.state = stringCell(row, iState);
        info.dataSourceType = stringCell(row, iSrc);
        info.currentTaskNum = intCell(row, iTasks);
        info.progress = stringCell(row, iProg);
        info.reasonOfStateChanged = stringCell(row, iReason);
        info.createTime = stringCell(row, iCreate);
        info.pauseTime = stringCell(row, iPause);
        out.append(info);
    }
    return out;
}

QString buildDorisPauseRoutineLoadSql(const QString &dbName, const QString &jobName) {
    return QStringLiteral("PAUSE ROUTINE LOAD FOR %1;").arg(buildRoutineLoadForClause(dbName, jobName));
}

QString buildDorisResumeRoutineLoadSql(const QString &dbName, const QString &jobName) {
    return QStringLiteral("RESUME ROUTINE LOAD FOR %1;").arg(buildRoutineLoadForClause(dbName, jobName));
}

QString buildDorisStopRoutineLoadSql(const QString &dbName, const QString &jobName) {
    return QStringLiteral("STOP ROUTINE LOAD FOR %1;").arg(buildRoutineLoadForClause(dbName, jobName));
}

QString buildDorisRoutineLoadActionSql(DorisRoutineLoadAction action,
                                       const QString &dbName,
                                       const QString &jobName) {
    switch (action) {
    case DorisRoutineLoadAction::Pause:
        return buildDorisPauseRoutineLoadSql(dbName, jobName);
    case DorisRoutineLoadAction::Resume:
        return buildDorisResumeRoutineLoadSql(dbName, jobName);
    case DorisRoutineLoadAction::Stop:
        return buildDorisStopRoutineLoadSql(dbName, jobName);
    }
    throw std::runtime_error(trText(QStringLiteral("未知的 Routine Load 操作")).toStdString());
}

// ---------------------------------------------------------------------------
// 3. Replica & Bucket Health
// ---------------------------------------------------------------------------

QString buildDorisShowReplicaStatusSql(const QString &dbName,
                                       const QString &tableName,
                                       const QString &partitionName,
                                       bool unhealthyOnly) {
    const QString target = formatDorisQualifiedName(dbName, tableName, trText(QStringLiteral("表名")));
    QString sql = QStringLiteral("ADMIN SHOW REPLICA STATUS FROM %1").arg(target);
    const QString partTrimmed = partitionName.trimmed();
    if (!partTrimmed.isEmpty())
        sql += buildOptionalPartitionClause(QStringList{partTrimmed});
    if (unhealthyOnly)
        sql += QStringLiteral(" WHERE STATUS != 'OK'");
    sql += QLatin1Char(';');
    return sql;
}

QVector<DorisReplicaStatusInfo> parseDorisReplicaStatus(const QueryResult &result) {
    QVector<DorisReplicaStatusInfo> out;
    const int iTablet = findColumnIndex(result, QStringList{QStringLiteral("tabletid")});
    const int iReplica = findColumnIndex(result, QStringList{QStringLiteral("replicaid")});
    const int iBackend = findColumnIndex(result, QStringList{QStringLiteral("backendid")});
    const int iVersion = findColumnIndex(result, QStringList{QStringLiteral("version")});
    const int iLastFail = findColumnIndex(result, QStringList{QStringLiteral("lastfailedversion")});
    const int iLastOk = findColumnIndex(result, QStringList{QStringLiteral("lastsuccessversion")});
    const int iVerCnt = findColumnIndex(result, QStringList{QStringLiteral("versioncount")});
    const int iDataSize = findColumnIndex(result, QStringList{QStringLiteral("localdatasize"), QStringLiteral("datasize")});
    const int iRowCount = findColumnIndex(result, QStringList{QStringLiteral("rowcount")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iBad = findColumnIndex(result, QStringList{QStringLiteral("isbad")});
    const int iForceBad = findColumnIndex(result, QStringList{QStringLiteral("issetbadforce")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisReplicaStatusInfo info;
        info.tabletId = int64Cell(row, iTablet);
        info.replicaId = int64Cell(row, iReplica);
        info.backendId = int64Cell(row, iBackend);
        info.version = int64Cell(row, iVersion);
        info.lastFailedVersion = int64Cell(row, iLastFail, -1);
        info.lastSuccessVersion = int64Cell(row, iLastOk, -1);
        info.versionCount = int64Cell(row, iVerCnt);
        info.dataSize = int64Cell(row, iDataSize);
        info.rowCount = int64Cell(row, iRowCount);
        info.state = stringCell(row, iState);
        info.isBad = boolCell(row, iBad);
        info.isSetBadForce = boolCell(row, iForceBad);
        info.status = stringCell(row, iStatus);
        out.append(info);
    }
    return out;
}

QString buildDorisShowDataSql(const QString &dbName, const QString &tableName) {
    const QString dbTrimmed = dbName.trimmed();
    const QString tableTrimmed = tableName.trimmed();
    if (!tableTrimmed.isEmpty()) {
        return QStringLiteral("SHOW DATA FROM %1;")
            .arg(formatDorisQualifiedName(dbTrimmed, tableTrimmed, trText(QStringLiteral("表名"))));
    }
    if (!dbTrimmed.isEmpty()) {
        return QStringLiteral("SHOW DATA FROM %1;")
            .arg(quoteDorisIdentifier(dbTrimmed, trText(QStringLiteral("数据库名称"))));
    }
    return QStringLiteral("SHOW DATA;");
}

QVector<DorisDataSizeInfo> parseDorisDataSizes(const QueryResult &result) {
    QVector<DorisDataSizeInfo> out;
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("tablename")});
    const int iIndex = findColumnIndex(result, QStringList{QStringLiteral("indexname")});
    const int iSize = findColumnIndex(result, QStringList{QStringLiteral("size")});
    const int iReplica = findColumnIndex(result, QStringList{QStringLiteral("replicacount")});
    const int iRemote = findColumnIndex(result, QStringList{QStringLiteral("remotesize")});
    const int iRows = findColumnIndex(result, QStringList{QStringLiteral("rowcount")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisDataSizeInfo info;
        info.tableName = stringCell(row, iTable);
        info.indexName = stringCell(row, iIndex);
        info.size = stringCell(row, iSize);
        info.replicaCount = stringCell(row, iReplica);
        info.remoteSize = stringCell(row, iRemote);
        info.rowCount = int64Cell(row, iRows);
        out.append(info);
    }
    return out;
}

QString buildDorisAdminRepairTableSql(const QString &dbName,
                                      const QString &tableName,
                                      const QStringList &partitions) {
    const QString target = formatDorisQualifiedName(dbName, tableName, trText(QStringLiteral("表名")));
    return QStringLiteral("ADMIN REPAIR TABLE %1%2;")
        .arg(target, buildOptionalPartitionClause(partitions));
}

QString buildDorisAdminSetReplicaStatusSql(qint64 tabletId,
                                           qint64 backendId,
                                           const QString &status) {
    if (tabletId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("Tablet ID 必须为正整数")).toStdString());
    }
    if (backendId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("Backend ID 必须为正整数")).toStdString());
    }
    const QString normalized = status.trimmed().toLower();
    if (normalized != QLatin1String("bad") &&
        normalized != QLatin1String("ok") &&
        normalized != QLatin1String("drop")) {
        throw std::runtime_error(
            trText(QStringLiteral("副本状态仅支持 bad、ok 或 drop")).toStdString());
    }
    return QStringLiteral(
               "ADMIN SET REPLICA STATUS PROPERTIES(\"tablet_id\" = \"%1\", \"backend_id\" = \"%2\", \"status\" = \"%3\");")
        .arg(tabletId)
        .arg(backendId)
        .arg(normalized);
}

// ---------------------------------------------------------------------------
// 4. Compaction, Processlist, Kill & Resource Groups
// ---------------------------------------------------------------------------

QString buildDorisCompactionsProcSql() {
    return QStringLiteral("SHOW PROC '/compactions';");
}

QString buildDorisShowTabletsSql(const QString &dbName,
                                 const QString &tableName,
                                 int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    const QString target = formatDorisQualifiedName(dbName, tableName, trText(QStringLiteral("表名")));
    return QStringLiteral("SHOW TABLETS FROM %1 LIMIT %2;").arg(target).arg(boundedLimit);
}

QVector<DorisCompactionInfo> parseDorisCompactions(const QueryResult &result) {
    QVector<DorisCompactionInfo> out;
    const int iTablet = findColumnIndex(result, QStringList{QStringLiteral("tabletid")});
    const int iBackend = findColumnIndex(result, QStringList{QStringLiteral("backendid")});
    const int iVerCnt = findColumnIndex(result, QStringList{QStringLiteral("versioncount")});
    const int iCompStatus = findColumnIndex(result, QStringList{QStringLiteral("compactionstatus"), QStringLiteral("status")});
    const int iDataSize = findColumnIndex(result, QStringList{QStringLiteral("datasize"), QStringLiteral("localdatasize")});
    const int iRowCount = findColumnIndex(result, QStringList{QStringLiteral("rowcount")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iUrl = findColumnIndex(result, QStringList{QStringLiteral("metaurl"), QStringLiteral("compactionstatus")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisCompactionInfo info;
        info.tabletId = int64Cell(row, iTablet);
        info.backendId = int64Cell(row, iBackend);
        info.versionCount = int64Cell(row, iVerCnt);
        info.compactionStatus = stringCell(row, iCompStatus);
        info.dataSize = stringCell(row, iDataSize);
        info.rowCount = int64Cell(row, iRowCount);
        info.state = stringCell(row, iState);
        info.detailUrl = stringCell(row, iUrl);
        out.append(info);
    }
    return out;
}

QString buildDorisShowProcesslistSql() {
    return QStringLiteral("SHOW FULL PROCESSLIST;");
}

QVector<DorisProcessInfo> parseDorisProcesslist(const QueryResult &result) {
    QVector<DorisProcessInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("id"), QStringLiteral("connectionid")});
    const int iUser = findColumnIndex(result, QStringList{QStringLiteral("user")});
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("db")});
    const int iCmd = findColumnIndex(result, QStringList{QStringLiteral("command")});
    const int iTime = findColumnIndex(result, QStringList{QStringLiteral("time")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iInfo = findColumnIndex(result, QStringList{QStringLiteral("info")});
    const int iPending = findColumnIndex(result, QStringList{QStringLiteral("ispending")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisProcessInfo info;
        info.id = int64Cell(row, iId);
        info.user = stringCell(row, iUser);
        info.host = stringCell(row, iHost);
        info.db = stringCell(row, iDb);
        info.command = stringCell(row, iCmd);
        info.timeSec = int64Cell(row, iTime);
        info.state = stringCell(row, iState);
        info.info = stringCell(row, iInfo);
        info.isPending = boolCell(row, iPending);
        out.append(info);
    }
    return out;
}

QString buildDorisKillSql(qint64 connectionId, bool queryOnly) {
    if (connectionId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("会话 ID 必须为正整数")).toStdString());
    }
    return queryOnly
        ? QStringLiteral("KILL QUERY %1;").arg(connectionId)
        : QStringLiteral("KILL %1;").arg(connectionId);
}

QString buildDorisShowResourceGroupsSql(bool includeAll) {
    return includeAll
        ? QStringLiteral("SHOW RESOURCE GROUPS ALL;")
        : QStringLiteral("SHOW RESOURCE GROUPS;");
}

QVector<DorisResourceGroupInfo> parseDorisResourceGroups(const QueryResult &result) {
    QVector<DorisResourceGroupInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("id")});
    const int iCpu = findColumnIndex(result, QStringList{QStringLiteral("cpu_core_limit"), QStringLiteral("cpu_weight")});
    const int iMem = findColumnIndex(result, QStringList{QStringLiteral("mem_limit")});
    const int iConc = findColumnIndex(result, QStringList{QStringLiteral("concurrency_limit"), QStringLiteral("concurrent_limit")});
    const int iBig = findColumnIndex(result, QStringList{QStringLiteral("big_query_cpu_second_limit"), QStringLiteral("big_query_scan_rows_limit")});
    const int iCls = findColumnIndex(result, QStringList{QStringLiteral("classifiers")});
    const int iProp = findColumnIndex(result, QStringList{QStringLiteral("properties"), QStringLiteral("item")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisResourceGroupInfo info;
        info.name = stringCell(row, iName);
        info.id = stringCell(row, iId);
        info.cpuWeight = stringCell(row, iCpu);
        info.memLimit = stringCell(row, iMem);
        info.concurrencyLimit = stringCell(row, iConc);
        info.bigQueryLimit = stringCell(row, iBig);
        info.classifiers = stringCell(row, iCls);
        info.properties = stringCell(row, iProp);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult executeDorisDbaSql(const ConnectionProfile &profile,
                               const QString &sql,
                               const Cancellation &cancel,
                               QueryLimits limits) {
    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 %1 数据库会话"))
                            .arg(dorisEngineDisplayName(profile.driver));
            return err;
        }
        return db->execute(sql, limits, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 %1 DBA 命令时发生未知错误"))
                        .arg(dorisEngineDisplayName(profile.driver));
        return err;
    }
}

} // namespace quesail
