// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/doris_mv_ops.hpp"

#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

bool containsControlChars(const QString &text, bool allowNewlines) {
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

void ensureValidText(const QString &value,
                     const QString &label,
                     bool required,
                     bool allowNewlines = false) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

QString escapeSqlLiteral(const QString &value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return escaped;
}

QString quoteSqlLiteral(const QString &value, const QString &label) {
    ensureValidText(value, label, false, false);
    return QLatin1Char('\'') + escapeSqlLiteral(value) + QLatin1Char('\'');
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

QString normalizeKeyword(const QString &raw) {
    static const QRegularExpression wsRe(QStringLiteral("\\s+"));
    QString norm = raw.trimmed().toUpper();
    norm.replace(wsRe, QStringLiteral(" "));
    return norm;
}

QString stripTrailingSemicolon(const QString &sql) {
    QString trimmed = sql.trimmed();
    while (trimmed.endsWith(QLatin1Char(';'))) {
        trimmed.chop(1);
        trimmed = trimmed.trimmed();
    }
    return trimmed;
}

bool isAllAsciiDigits(const QString &text) {
    if (text.isEmpty())
        return false;
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch < '0' || ch > '9')
            return false;
    }
    return true;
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

} // namespace

QString buildDorisShowAsyncMvsSql(const QString &dbName) {
    const QString trimmed = dbName.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("SHOW MATERIALIZED VIEWS;");
    return QStringLiteral("SELECT * FROM mv_infos('database'=%1);")
        .arg(quoteSqlLiteral(trimmed, trText(QStringLiteral("数据库名称"))));
}

QVector<DorisAsyncMvInfo> parseDorisAsyncMvs(const QueryResult &result) {
    QVector<DorisAsyncMvInfo> out;
    const int iId = findColumnIndex(result, QStringList{
        QStringLiteral("id"),
        QStringLiteral("materializedviewid"),
        QStringLiteral("mv_id")});
    const int iName = findColumnIndex(result, QStringList{
        QStringLiteral("name"),
        QStringLiteral("materializedviewname"),
        QStringLiteral("mv_name")});
    const int iJob = findColumnIndex(result, QStringList{
        QStringLiteral("jobname"),
        QStringLiteral("job_name")});
    const int iState = findColumnIndex(result, QStringList{
        QStringLiteral("state"),
        QStringLiteral("status")});
    const int iSchemaChange = findColumnIndex(result, QStringList{
        QStringLiteral("schemachangedetail"),
        QStringLiteral("schema_change_detail")});
    const int iRefreshState = findColumnIndex(result, QStringList{
        QStringLiteral("refreshstate"),
        QStringLiteral("refresh_state")});
    const int iRefreshInfo = findColumnIndex(result, QStringList{
        QStringLiteral("refreshinfo"),
        QStringLiteral("refresh_info"),
        QStringLiteral("refreshtype"),
        QStringLiteral("refresh_type")});
    const int iQuerySql = findColumnIndex(result, QStringList{
        QStringLiteral("querysql"),
        QStringLiteral("query_sql"),
        QStringLiteral("text")});
    const int iPartitionInfo = findColumnIndex(result, QStringList{
        QStringLiteral("mvpartitioninfo"),
        QStringLiteral("mv_partition_info"),
        QStringLiteral("partitiontype"),
        QStringLiteral("partitioninfo")});
    const int iSync = findColumnIndex(result, QStringList{
        QStringLiteral("syncwithbasetables"),
        QStringLiteral("sync_with_base_tables")});
    const int iLastRefresh = findColumnIndex(result, QStringList{
        QStringLiteral("lastrefreshtime"),
        QStringLiteral("last_refresh_time"),
        QStringLiteral("refreshtime"),
        QStringLiteral("lastrefreshstarttime")});
    const int iError = findColumnIndex(result, QStringList{
        QStringLiteral("errormsg"),
        QStringLiteral("error_msg"),
        QStringLiteral("errmsg"),
        QStringLiteral("errormessage"),
        QStringLiteral("msg")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisAsyncMvInfo info;
        info.id = stringCell(row, iId);
        info.name = stringCell(row, iName);
        info.jobName = stringCell(row, iJob);
        info.state = stringCell(row, iState);
        info.schemaChangeDetail = stringCell(row, iSchemaChange);
        info.refreshState = stringCell(row, iRefreshState);
        info.refreshInfo = stringCell(row, iRefreshInfo);
        info.querySql = stringCell(row, iQuerySql);
        info.mvPartitionInfo = stringCell(row, iPartitionInfo);
        info.syncWithBaseTables = boolCell(row, iSync);
        info.lastRefreshTime = stringCell(row, iLastRefresh);
        info.errorMsg = stringCell(row, iError);
        out.append(info);
    }
    return out;
}

QString buildDorisShowMvTasksSql(const QString &mvJobOrName, int limit) {
    const int clamped = clampLimit(limit, 1, 500);
    QString sql = QStringLiteral("SELECT * FROM tasks('type'='mv')");
    const QString filter = mvJobOrName.trimmed();
    if (!filter.isEmpty()) {
        sql += QStringLiteral(" WHERE JobName = %1")
                   .arg(quoteSqlLiteral(filter, trText(QStringLiteral("物化视图作业名"))));
    }
    sql += QStringLiteral(" ORDER BY CreateTime DESC LIMIT %1;").arg(clamped);
    return sql;
}

QVector<DorisMvTaskInfo> parseDorisMvTasks(const QueryResult &result) {
    QVector<DorisMvTaskInfo> out;
    const int iTaskId = findColumnIndex(result, QStringList{
        QStringLiteral("taskid"),
        QStringLiteral("task_id"),
        QStringLiteral("id")});
    const int iJobName = findColumnIndex(result, QStringList{
        QStringLiteral("jobname"),
        QStringLiteral("job_name"),
        QStringLiteral("mvname")});
    const int iCreateTime = findColumnIndex(result, QStringList{
        QStringLiteral("createtime"),
        QStringLiteral("create_time")});
    const int iStartTime = findColumnIndex(result, QStringList{
        QStringLiteral("starttime"),
        QStringLiteral("start_time")});
    const int iFinishTime = findColumnIndex(result, QStringList{
        QStringLiteral("finishtime"),
        QStringLiteral("finish_time")});
    const int iDuration = findColumnIndex(result, QStringList{
        QStringLiteral("durationms"),
        QStringLiteral("duration_ms"),
        QStringLiteral("duration")});
    const int iStatus = findColumnIndex(result, QStringList{
        QStringLiteral("status"),
        QStringLiteral("state")});
    const int iExecuteSql = findColumnIndex(result, QStringList{
        QStringLiteral("executesql"),
        QStringLiteral("execute_sql"),
        QStringLiteral("querysql")});
    const int iErrorMsg = findColumnIndex(result, QStringList{
        QStringLiteral("errormsg"),
        QStringLiteral("error_msg"),
        QStringLiteral("errmsg"),
        QStringLiteral("errormessage")});
    const int iProgress = findColumnIndex(result, QStringList{
        QStringLiteral("progress")});
    const int iPartitions = findColumnIndex(result, QStringList{
        QStringLiteral("refreshedpartitions"),
        QStringLiteral("refreshed_partitions"),
        QStringLiteral("partitions")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisMvTaskInfo task;
        task.taskId = stringCell(row, iTaskId);
        task.jobName = stringCell(row, iJobName);
        task.createTime = stringCell(row, iCreateTime);
        task.startTime = stringCell(row, iStartTime);
        task.finishTime = stringCell(row, iFinishTime);
        task.durationMs = int64Cell(row, iDuration);
        task.status = stringCell(row, iStatus);
        task.executeSql = stringCell(row, iExecuteSql);
        task.errorMsg = stringCell(row, iErrorMsg);
        task.progress = stringCell(row, iProgress);
        task.refreshedPartitions = stringCell(row, iPartitions);
        out.append(task);
    }
    return out;
}

QString buildDorisCreateAsyncMvSql(const DorisAsyncMvCreateSpec &spec) {
    const QString fqn = formatDorisQualifiedName(
        spec.dbName, spec.mvName, trText(QStringLiteral("物化视图名称")));

    ensureValidText(spec.querySql, trText(QStringLiteral("查询 SQL")), true, true);
    const QString cleanQuery = stripTrailingSemicolon(spec.querySql);
    if (cleanQuery.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("查询 SQL 不能为空")).toStdString());
    }

    const QString buildMode = normalizeKeyword(spec.buildMode);
    if (buildMode != QLatin1String("IMMEDIATE") && buildMode != QLatin1String("DEFERRED")) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的构建模式：%1（仅支持 IMMEDIATE 或 DEFERRED）"))
                .arg(spec.buildMode)
                .toStdString());
    }

    const QString refreshMethod = normalizeKeyword(spec.refreshMethod);
    if (refreshMethod != QLatin1String("AUTO") && refreshMethod != QLatin1String("COMPLETE")) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的刷新方式：%1（仅支持 AUTO 或 COMPLETE）"))
                .arg(spec.refreshMethod)
                .toStdString());
    }

    const QString refreshTrigger = normalizeKeyword(spec.refreshTrigger);
    if (refreshTrigger != QLatin1String("ON MANUAL") &&
        refreshTrigger != QLatin1String("ON COMMIT") &&
        refreshTrigger != QLatin1String("ON SCHEDULE")) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的刷新触发器：%1（仅支持 ON MANUAL、ON COMMIT 或 ON SCHEDULE）"))
                .arg(spec.refreshTrigger)
                .toStdString());
    }

    const QString scheduleUnit = normalizeKeyword(spec.scheduleIntervalUnit);
    if (!scheduleUnit.isEmpty() || refreshTrigger == QLatin1String("ON SCHEDULE")) {
        if (scheduleUnit != QLatin1String("MINUTE") &&
            scheduleUnit != QLatin1String("HOUR") &&
            scheduleUnit != QLatin1String("DAY")) {
            throw std::runtime_error(
                trText(QStringLiteral("不支持的调度时间单位：%1（仅支持 MINUTE、HOUR 或 DAY）"))
                    .arg(spec.scheduleIntervalUnit)
                    .toStdString());
        }
    }
    if (refreshTrigger == QLatin1String("ON SCHEDULE") && spec.scheduleIntervalValue < 1) {
        throw std::runtime_error(
            trText(QStringLiteral("调度间隔必须大于等于 1")).toStdString());
    }

    if (spec.buckets < 1) {
        throw std::runtime_error(
            trText(QStringLiteral("分桶数必须大于等于 1")).toStdString());
    }
    if (spec.replicationNum < 1) {
        throw std::runtime_error(
            trText(QStringLiteral("副本数必须大于等于 1")).toStdString());
    }

    QString refreshClause;
    if (refreshTrigger == QLatin1String("ON SCHEDULE")) {
        refreshClause = QStringLiteral("REFRESH %1 ON SCHEDULE EVERY %2 %3")
                            .arg(refreshMethod)
                            .arg(spec.scheduleIntervalValue)
                            .arg(scheduleUnit);
    } else {
        refreshClause = QStringLiteral("REFRESH %1 %2").arg(refreshMethod, refreshTrigger);
    }

    QStringList lines;
    lines.append(QStringLiteral("CREATE MATERIALIZED VIEW %1").arg(fqn));
    lines.append(QStringLiteral("BUILD %1 %2").arg(buildMode, refreshClause));

    const QString comment = spec.comment.trimmed();
    if (!comment.isEmpty()) {
        lines.append(QStringLiteral("COMMENT %1")
                         .arg(quoteSqlLiteral(comment, trText(QStringLiteral("备注")))));
    }

    const QString partitionBy = spec.partitionBy.trimmed();
    if (!partitionBy.isEmpty()) {
        ensureValidText(partitionBy, trText(QStringLiteral("分区表达式")), false, false);
        const QString upperPart = partitionBy.toUpper();
        if (upperPart.startsWith(QLatin1String("PARTITION BY"))) {
            lines.append(partitionBy);
        } else if (partitionBy.startsWith(QLatin1Char('(')) && partitionBy.endsWith(QLatin1Char(')'))) {
            lines.append(QStringLiteral("PARTITION BY %1").arg(partitionBy));
        } else {
            lines.append(QStringLiteral("PARTITION BY (%1)").arg(partitionBy));
        }
    }

    const QString distributedBy = spec.distributedBy.trimmed();
    if (!distributedBy.isEmpty()) {
        ensureValidText(distributedBy, trText(QStringLiteral("分桶表达式")), false, false);
        const QString upperDist = distributedBy.toUpper();
        if (upperDist.startsWith(QLatin1String("DISTRIBUTED BY"))) {
            lines.append(distributedBy);
        } else if (upperDist == QLatin1String("RANDOM")) {
            lines.append(QStringLiteral("DISTRIBUTED BY RANDOM BUCKETS %1").arg(spec.buckets));
        } else if (upperDist.startsWith(QLatin1String("HASH(")) ||
                   upperDist.startsWith(QLatin1String("HASH ")) ||
                   upperDist.startsWith(QLatin1String("RANDOM "))) {
            lines.append(QStringLiteral("DISTRIBUTED BY %1 BUCKETS %2")
                             .arg(distributedBy)
                             .arg(spec.buckets));
        } else {
            lines.append(QStringLiteral("DISTRIBUTED BY HASH(%1) BUCKETS %2")
                             .arg(distributedBy)
                             .arg(spec.buckets));
        }
    } else {
        lines.append(QStringLiteral("DISTRIBUTED BY RANDOM BUCKETS %1").arg(spec.buckets));
    }

    lines.append(QStringLiteral("PROPERTIES (\n    \"replication_num\" = \"%1\"\n)")
                     .arg(spec.replicationNum));
    lines.append(QStringLiteral("AS\n%1;").arg(cleanQuery));
    return lines.join(QLatin1Char('\n'));
}

QString buildDorisRefreshMvSql(const QString &dbName,
                               const QString &mvName,
                               bool complete,
                               const QStringList &partitions) {
    const QString fqn = formatDorisQualifiedName(
        dbName, mvName, trText(QStringLiteral("物化视图名称")));
    QStringList quotedPartitions;
    for (int i = 0; i < int(partitions.size()); ++i) {
        const QString part = partitions.at(i).trimmed();
        if (part.isEmpty())
            continue;
        quotedPartitions.append(quoteDorisIdentifier(part, trText(QStringLiteral("分区名"))));
    }
    if (!quotedPartitions.isEmpty()) {
        return QStringLiteral("REFRESH MATERIALIZED VIEW %1 PARTITIONS (%2);")
            .arg(fqn, quotedPartitions.join(QStringLiteral(", ")));
    }
    return QStringLiteral("REFRESH MATERIALIZED VIEW %1 %2;")
        .arg(fqn, complete ? QStringLiteral("COMPLETE") : QStringLiteral("AUTO"));
}

QString buildDorisPauseMvSql(const QString &dbName, const QString &mvName) {
    const QString fqn = formatDorisQualifiedName(
        dbName, mvName, trText(QStringLiteral("物化视图名称")));
    return QStringLiteral("PAUSE MATERIALIZED VIEW JOB ON %1;").arg(fqn);
}

QString buildDorisResumeMvSql(const QString &dbName, const QString &mvName) {
    const QString fqn = formatDorisQualifiedName(
        dbName, mvName, trText(QStringLiteral("物化视图名称")));
    return QStringLiteral("RESUME MATERIALIZED VIEW JOB ON %1;").arg(fqn);
}

QString buildDorisCancelMvTaskSql(const QString &dbName,
                                  const QString &mvName,
                                  const QString &taskName) {
    const QString fqn = formatDorisQualifiedName(
        dbName, mvName, trText(QStringLiteral("物化视图名称")));
    const QString trimmedTask = taskName.trimmed();
    if (trimmedTask.isEmpty())
        return QStringLiteral("CANCEL MATERIALIZED VIEW TASK ON %1;").arg(fqn);
    ensureValidText(trimmedTask, trText(QStringLiteral("任务名称或 ID")), true, false);
    if (isAllAsciiDigits(trimmedTask)) {
        return QStringLiteral("CANCEL MATERIALIZED VIEW TASK %1 ON %2;")
            .arg(trimmedTask, fqn);
    }
    return QStringLiteral("CANCEL MATERIALIZED VIEW TASK %1 ON %2;")
        .arg(quoteDorisIdentifier(trimmedTask, trText(QStringLiteral("任务名称"))), fqn);
}

QString buildDorisDropAsyncMvSql(const QString &dbName,
                                 const QString &mvName,
                                 bool ifExists) {
    const QString fqn = formatDorisQualifiedName(
        dbName, mvName, trText(QStringLiteral("物化视图名称")));
    return QStringLiteral("DROP MATERIALIZED VIEW %1%2;")
        .arg(ifExists ? QStringLiteral("IF EXISTS ") : QString{}, fqn);
}

} // namespace quesail
