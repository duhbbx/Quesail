// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/clickhouse_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultDbaMaxRows = 200;
constexpr qint64 kDefaultDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultDbaMaxCellBytes = 32768;
constexpr int kMaxIdentifierLength = 256;
constexpr int kMaxLiteralLength = 256;

QueryLimits defaultDbaLimits() {
    return QueryLimits{kDefaultDbaMaxRows, kDefaultDbaMaxBytes, kDefaultDbaMaxCellBytes};
}

bool containsControlChars(const QString &text) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch < 0x20 || ch == 0x7f)
            return true;
    }
    return false;
}

void ensureSingleLineValue(const QString &value, const QString &label, int maxLen) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (int(trimmed.size()) > maxLen) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过上限（%2 字符）")).arg(label).arg(maxLen).toStdString());
    }
    if (containsControlChars(value)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

void ensureSafeOptionalFilter(const QString &value, const QString &label, int maxLen) {
    if (int(value.trimmed().size()) > maxLen) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过上限（%2 字符）")).arg(label).arg(maxLen).toStdString());
    }
    if (containsControlChars(value)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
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

qint64 int64Cell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d))
        return static_cast<qint64>(d);
    return 0;
}

int intCell(const QVector<QVariant> &row, int index) {
    return static_cast<int>(int64Cell(row, index));
}

double doubleCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0.0;
    bool ok = false;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d))
        return d;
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

QString escapeQuotedString(const QString &value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return escaped;
}

QString buildWhereClause(const QStringList &conditions) {
    if (conditions.isEmpty())
        return {};
    return QStringLiteral(" WHERE ") + conditions.join(QStringLiteral(" AND "));
}

bool hasSqlInjectionToken(const QString &value) {
    return value.contains(QLatin1Char(';')) ||
           value.contains(QStringLiteral("--")) ||
           value.contains(QStringLiteral("/*")) ||
           value.contains(QStringLiteral("*/"));
}

void rejectInjectionChars(const QString &value, const QString &label) {
    if (hasSqlInjectionToken(value)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法 SQL 分隔或注释字符")).arg(label).toStdString());
    }
}

QString buildQualifiedTable(const QString &database, const QString &table) {
    return quoteClickHouseIdentifier(database, trText(QStringLiteral("数据库名"))) +
           QLatin1Char('.') +
           quoteClickHouseIdentifier(table, trText(QStringLiteral("表名")));
}

QueryResult runBoundedQuery(const ConnectionProfile &profile,
                            const QString &sql,
                            const Cancellation &cancel,
                            QueryLimits limits,
                            QString *errorOut) {
    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        if (errorOut)
            *errorOut = trText(QStringLiteral("操作已取消"));
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 ClickHouse 数据库会话"));
            if (errorOut)
                *errorOut = err.error;
            return err;
        }
        QueryResult res = db->execute(sql, limits, cancel);
        if (res.cancelled && errorOut && res.error.isEmpty()) {
            *errorOut = trText(QStringLiteral("操作已取消"));
        } else if (!res.error.isEmpty() && errorOut) {
            *errorOut = res.error;
        }
        return res;
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        if (errorOut)
            *errorOut = err.error;
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 ClickHouse DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Identifier & Literal Validation / Quoting
// ---------------------------------------------------------------------------

QString quoteClickHouseIdentifier(const QString &identifier, const QString &label) {
    const QString effectiveLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    ensureSingleLineValue(identifier, effectiveLabel, kMaxIdentifierLength);
    QString trimmed = identifier.trimmed();
    rejectInjectionChars(trimmed, effectiveLabel);
    trimmed.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QLatin1Char('`') + trimmed + QLatin1Char('`');
}

QString quoteClickHouseLiteral(const QString &value, const QString &label) {
    const QString effectiveLabel = label.isEmpty() ? trText(QStringLiteral("字符串参数")) : label;
    ensureSingleLineValue(value, effectiveLabel, kMaxLiteralLength);
    const QString trimmed = value.trimmed();
    return QLatin1Char('\'') + escapeQuotedString(trimmed) + QLatin1Char('\'');
}

QString quoteClickHousePartitionId(const QString &partitionId) {
    const QString label = trText(QStringLiteral("分区 ID"));
    ensureSingleLineValue(partitionId, label, kMaxLiteralLength);
    const QString trimmed = partitionId.trimmed();
    rejectInjectionChars(trimmed, label);
    return QLatin1Char('\'') + escapeQuotedString(trimmed) + QLatin1Char('\'');
}

QString quoteClickHouseMutationId(const QString &mutationId) {
    const QString label = trText(QStringLiteral("Mutation ID"));
    ensureSingleLineValue(mutationId, label, kMaxLiteralLength);
    const QString trimmed = mutationId.trimmed();
    rejectInjectionChars(trimmed, label);
    return QLatin1Char('\'') + escapeQuotedString(trimmed) + QLatin1Char('\'');
}

QString quoteClickHouseQueryId(const QString &queryId) {
    const QString label = trText(QStringLiteral("查询 ID"));
    ensureSingleLineValue(queryId, label, kMaxLiteralLength);
    const QString trimmed = queryId.trimmed();
    rejectInjectionChars(trimmed, label);
    return QLatin1Char('\'') + escapeQuotedString(trimmed) + QLatin1Char('\'');
}

// ---------------------------------------------------------------------------
// 1. Partitions & Parts Health (system.parts)
// ---------------------------------------------------------------------------

QString buildClickHousePartsSummarySql(const QString &database,
                                       const QString &table,
                                       int limit) {
    ensureSafeOptionalFilter(database, trText(QStringLiteral("数据库过滤")), kMaxIdentifierLength);
    ensureSafeOptionalFilter(table, trText(QStringLiteral("表过滤")), kMaxIdentifierLength);
    const int safeLimit = clampLimit(limit, 1, 500);

    QStringList where;
    where.append(QStringLiteral("active = 1"));
    if (!database.trimmed().isEmpty()) {
        where.append(QStringLiteral("database = '%1'").arg(escapeQuotedString(database.trimmed())));
    }
    if (!table.trimmed().isEmpty()) {
        where.append(QStringLiteral("table = '%1'").arg(escapeQuotedString(table.trimmed())));
    }

    return QStringLiteral(
               "SELECT database, table, partition, count() AS parts, sum(rows) AS rows, "
               "sum(bytes_on_disk) AS bytes_on_disk, "
               "sum(data_uncompressed_bytes) AS uncompressed_bytes, "
               "if(sum(bytes_on_disk) > 0, round(sum(data_uncompressed_bytes) / sum(bytes_on_disk), 2), 0.0) AS compression_ratio, "
               "min(min_time) AS min_time, max(max_time) AS max_time "
               "FROM system.parts%1 "
               "GROUP BY database, table, partition "
               "ORDER BY bytes_on_disk DESC "
               "LIMIT %2;")
        .arg(buildWhereClause(where))
        .arg(safeLimit);
}

QVector<ClickHousePartSummary> parseClickHousePartsSummary(const QueryResult &result) {
    const int dbCol = findColumnIndex(result, QStringList{QStringLiteral("database")});
    const int tblCol = findColumnIndex(result, QStringList{QStringLiteral("table")});
    const int partCol = findColumnIndex(result, QStringList{QStringLiteral("partition")});
    const int partsCol = findColumnIndex(result, QStringList{QStringLiteral("parts"), QStringLiteral("part_count")});
    const int rowsCol = findColumnIndex(result, QStringList{QStringLiteral("rows")});
    const int bytesCol = findColumnIndex(result, QStringList{QStringLiteral("bytes_on_disk"), QStringLiteral("bytes")});
    const int uncompCol = findColumnIndex(result, QStringList{QStringLiteral("uncompressed_bytes"), QStringLiteral("data_uncompressed_bytes")});
    const int ratioCol = findColumnIndex(result, QStringList{QStringLiteral("compression_ratio")});
    const int minTimeCol = findColumnIndex(result, QStringList{QStringLiteral("min_time")});
    const int maxTimeCol = findColumnIndex(result, QStringList{QStringLiteral("max_time")});

    QVector<ClickHousePartSummary> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        ClickHousePartSummary item;
        item.database = stringCell(row, dbCol);
        item.table = stringCell(row, tblCol);
        item.partition = stringCell(row, partCol);
        item.parts = int64Cell(row, partsCol);
        item.rows = int64Cell(row, rowsCol);
        item.bytesOnDisk = int64Cell(row, bytesCol);
        item.uncompressedBytes = int64Cell(row, uncompCol);
        if (ratioCol >= 0) {
            item.compressionRatio = doubleCell(row, ratioCol);
        } else if (item.bytesOnDisk > 0 && item.uncompressedBytes > 0) {
            item.compressionRatio = double(item.uncompressedBytes) / double(item.bytesOnDisk);
        }
        item.minTime = stringCell(row, minTimeCol);
        item.maxTime = stringCell(row, maxTimeCol);
        items.append(item);
    }
    return items;
}

QString buildClickHouseOptimizePartitionSql(const QString &database,
                                            const QString &table,
                                            const QString &partitionId,
                                            bool final) {
    const QString qualified = buildQualifiedTable(database, table);
    QString sql = QStringLiteral("OPTIMIZE TABLE %1").arg(qualified);
    if (!partitionId.trimmed().isEmpty()) {
        sql += QStringLiteral(" PARTITION ID %1").arg(quoteClickHousePartitionId(partitionId));
    }
    if (final)
        sql += QStringLiteral(" FINAL");
    sql += QLatin1Char(';');
    return sql;
}

QString buildClickHouseDetachPartitionSql(const QString &database,
                                          const QString &table,
                                          const QString &partitionId) {
    return QStringLiteral("ALTER TABLE %1 DETACH PARTITION ID %2;")
        .arg(buildQualifiedTable(database, table), quoteClickHousePartitionId(partitionId));
}

QString buildClickHouseAttachPartitionSql(const QString &database,
                                          const QString &table,
                                          const QString &partitionId) {
    return QStringLiteral("ALTER TABLE %1 ATTACH PARTITION ID %2;")
        .arg(buildQualifiedTable(database, table), quoteClickHousePartitionId(partitionId));
}

QString buildClickHouseDropPartitionSql(const QString &database,
                                        const QString &table,
                                        const QString &partitionId) {
    return QStringLiteral("ALTER TABLE %1 DROP PARTITION ID %2;")
        .arg(buildQualifiedTable(database, table), quoteClickHousePartitionId(partitionId));
}

// ---------------------------------------------------------------------------
// 2. Merges & Mutations (system.merges / system.mutations)
// ---------------------------------------------------------------------------

QString buildClickHouseMergesSql(const QString &database, int limit) {
    ensureSafeOptionalFilter(database, trText(QStringLiteral("数据库过滤")), kMaxIdentifierLength);
    const int safeLimit = clampLimit(limit, 1, 500);

    QStringList where;
    if (!database.trimmed().isEmpty()) {
        where.append(QStringLiteral("database = '%1'").arg(escapeQuotedString(database.trimmed())));
    }

    return QStringLiteral(
               "SELECT database, table, result_part_name, round(elapsed, 3) AS elapsed, "
               "round(progress, 4) AS progress, num_parts, rows_read, rows_written, "
               "bytes_read_uncompressed, memory_usage, is_mutation "
               "FROM system.merges%1 "
               "ORDER BY elapsed DESC "
               "LIMIT %2;")
        .arg(buildWhereClause(where))
        .arg(safeLimit);
}

QVector<ClickHouseMergeInfo> parseClickHouseDbaMerges(const QueryResult &result) {
    const int dbCol = findColumnIndex(result, QStringList{QStringLiteral("database")});
    const int tblCol = findColumnIndex(result, QStringList{QStringLiteral("table")});
    const int partCol = findColumnIndex(result, QStringList{QStringLiteral("result_part_name")});
    const int elapsedCol = findColumnIndex(result, QStringList{QStringLiteral("elapsed")});
    const int progCol = findColumnIndex(result, QStringList{QStringLiteral("progress")});
    const int numPartsCol = findColumnIndex(result, QStringList{QStringLiteral("num_parts")});
    const int readRowsCol = findColumnIndex(result, QStringList{QStringLiteral("rows_read")});
    const int writeRowsCol = findColumnIndex(result, QStringList{QStringLiteral("rows_written")});
    const int readBytesCol = findColumnIndex(result, QStringList{QStringLiteral("bytes_read_uncompressed")});
    const int memCol = findColumnIndex(result, QStringList{QStringLiteral("memory_usage")});
    const int mutCol = findColumnIndex(result, QStringList{QStringLiteral("is_mutation")});

    QVector<ClickHouseMergeInfo> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        ClickHouseMergeInfo item;
        item.database = stringCell(row, dbCol);
        item.table = stringCell(row, tblCol);
        item.resultPartName = stringCell(row, partCol);
        item.elapsed = doubleCell(row, elapsedCol);
        item.progress = doubleCell(row, progCol);
        item.numParts = int64Cell(row, numPartsCol);
        item.rowsRead = int64Cell(row, readRowsCol);
        item.rowsWritten = int64Cell(row, writeRowsCol);
        item.bytesReadUncompressed = int64Cell(row, readBytesCol);
        item.memoryUsage = int64Cell(row, memCol);
        item.isMutation = boolCell(row, mutCol);
        items.append(item);
    }
    return items;
}

QString buildClickHouseMutationsSql(const QString &database,
                                    bool onlyIncomplete,
                                    int limit) {
    ensureSafeOptionalFilter(database, trText(QStringLiteral("数据库过滤")), kMaxIdentifierLength);
    const int safeLimit = clampLimit(limit, 1, 500);

    QStringList where;
    if (!database.trimmed().isEmpty()) {
        where.append(QStringLiteral("database = '%1'").arg(escapeQuotedString(database.trimmed())));
    }
    if (onlyIncomplete) {
        where.append(QStringLiteral("is_done = 0"));
    }

    return QStringLiteral(
               "SELECT database, table, mutation_id, command, create_time, "
               "parts_to_do, is_done, latest_failed_part, latest_fail_time, latest_fail_reason "
               "FROM system.mutations%1 "
               "ORDER BY create_time DESC "
               "LIMIT %2;")
        .arg(buildWhereClause(where))
        .arg(safeLimit);
}

QVector<ClickHouseMutationInfo> parseClickHouseDbaMutations(const QueryResult &result) {
    const int dbCol = findColumnIndex(result, QStringList{QStringLiteral("database")});
    const int tblCol = findColumnIndex(result, QStringList{QStringLiteral("table")});
    const int idCol = findColumnIndex(result, QStringList{QStringLiteral("mutation_id")});
    const int cmdCol = findColumnIndex(result, QStringList{QStringLiteral("command")});
    const int timeCol = findColumnIndex(result, QStringList{QStringLiteral("create_time")});
    const int partsCol = findColumnIndex(result, QStringList{QStringLiteral("parts_to_do")});
    const int doneCol = findColumnIndex(result, QStringList{QStringLiteral("is_done")});
    const int failPartCol = findColumnIndex(result, QStringList{QStringLiteral("latest_failed_part")});
    const int failTimeCol = findColumnIndex(result, QStringList{QStringLiteral("latest_fail_time")});
    const int failReasonCol = findColumnIndex(result, QStringList{QStringLiteral("latest_fail_reason")});

    QVector<ClickHouseMutationInfo> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        ClickHouseMutationInfo item;
        item.database = stringCell(row, dbCol);
        item.table = stringCell(row, tblCol);
        item.mutationId = stringCell(row, idCol);
        item.command = stringCell(row, cmdCol);
        item.createTime = stringCell(row, timeCol);
        item.partsToDo = int64Cell(row, partsCol);
        item.isDone = boolCell(row, doneCol);
        item.latestFailedPart = stringCell(row, failPartCol);
        item.latestFailTime = stringCell(row, failTimeCol);
        item.latestFailReason = stringCell(row, failReasonCol);
        items.append(item);
    }
    return items;
}

QString buildClickHouseKillMutationSql(const QString &database,
                                       const QString &table,
                                       const QString &mutationId) {
    const QString dbLabel = trText(QStringLiteral("数据库名"));
    const QString tblLabel = trText(QStringLiteral("表名"));
    ensureSingleLineValue(database, dbLabel, kMaxIdentifierLength);
    ensureSingleLineValue(table, tblLabel, kMaxIdentifierLength);
    rejectInjectionChars(database.trimmed(), dbLabel);
    rejectInjectionChars(table.trimmed(), tblLabel);

    return QStringLiteral(
               "KILL MUTATION WHERE database = '%1' AND table = '%2' AND mutation_id = %3;")
        .arg(escapeQuotedString(database.trimmed()),
             escapeQuotedString(table.trimmed()),
             quoteClickHouseMutationId(mutationId));
}

// ---------------------------------------------------------------------------
// 3. Replicas, Replication Queue, Clusters & Disks
// ---------------------------------------------------------------------------

QString buildClickHouseDbaReplicasSql(const QString &database, int limit) {
    ensureSafeOptionalFilter(database, trText(QStringLiteral("数据库过滤")), kMaxIdentifierLength);
    const int safeLimit = clampLimit(limit, 1, 500);

    QStringList where;
    if (!database.trimmed().isEmpty()) {
        where.append(QStringLiteral("database = '%1'").arg(escapeQuotedString(database.trimmed())));
    }

    return QStringLiteral(
               "SELECT database, table, engine, is_leader, is_readonly, is_session_expired, "
               "queue_size, absolute_delay, active_replicas, total_replicas, "
               "log_pointer, total_parts "
               "FROM system.replicas%1 "
               "ORDER BY queue_size DESC, absolute_delay DESC "
               "LIMIT %2;")
        .arg(buildWhereClause(where))
        .arg(safeLimit);
}

QVector<ClickHouseReplicaInfo> parseClickHouseDbaReplicas(const QueryResult &result) {
    const int dbCol = findColumnIndex(result, QStringList{QStringLiteral("database")});
    const int tblCol = findColumnIndex(result, QStringList{QStringLiteral("table")});
    const int engCol = findColumnIndex(result, QStringList{QStringLiteral("engine")});
    const int leadCol = findColumnIndex(result, QStringList{QStringLiteral("is_leader")});
    const int roCol = findColumnIndex(result, QStringList{QStringLiteral("is_readonly")});
    const int expCol = findColumnIndex(result, QStringList{QStringLiteral("is_session_expired")});
    const int qCol = findColumnIndex(result, QStringList{QStringLiteral("queue_size")});
    const int delayCol = findColumnIndex(result, QStringList{QStringLiteral("absolute_delay")});
    const int activeCol = findColumnIndex(result, QStringList{QStringLiteral("active_replicas")});
    const int totalCol = findColumnIndex(result, QStringList{QStringLiteral("total_replicas")});
    const int logCol = findColumnIndex(result, QStringList{QStringLiteral("log_pointer")});
    const int partsCol = findColumnIndex(result, QStringList{QStringLiteral("total_parts")});

    QVector<ClickHouseReplicaInfo> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        ClickHouseReplicaInfo item;
        item.database = stringCell(row, dbCol);
        item.table = stringCell(row, tblCol);
        item.engine = stringCell(row, engCol);
        item.isLeader = boolCell(row, leadCol);
        item.isReadonly = boolCell(row, roCol);
        item.isSessionExpired = boolCell(row, expCol);
        item.queueSize = int64Cell(row, qCol);
        item.absoluteDelay = int64Cell(row, delayCol);
        item.activeReplicas = int64Cell(row, activeCol);
        item.totalReplicas = int64Cell(row, totalCol);
        item.logPointer = int64Cell(row, logCol);
        item.totalParts = int64Cell(row, partsCol);
        items.append(item);
    }
    return items;
}

QString buildClickHouseReplicationQueueSql(const QString &database,
                                           const QString &table,
                                           int limit) {
    ensureSafeOptionalFilter(database, trText(QStringLiteral("数据库过滤")), kMaxIdentifierLength);
    ensureSafeOptionalFilter(table, trText(QStringLiteral("表过滤")), kMaxIdentifierLength);
    const int safeLimit = clampLimit(limit, 1, 500);

    QStringList where;
    if (!database.trimmed().isEmpty()) {
        where.append(QStringLiteral("database = '%1'").arg(escapeQuotedString(database.trimmed())));
    }
    if (!table.trimmed().isEmpty()) {
        where.append(QStringLiteral("table = '%1'").arg(escapeQuotedString(table.trimmed())));
    }

    return QStringLiteral(
               "SELECT database, table, replica_name, position, node_name, type, "
               "new_part_name, num_tries, exception, last_postpone_reason "
               "FROM system.replication_queue%1 "
               "ORDER BY num_tries DESC, position ASC "
               "LIMIT %2;")
        .arg(buildWhereClause(where))
        .arg(safeLimit);
}

QVector<ClickHouseReplicationQueueEntry> parseClickHouseReplicationQueue(const QueryResult &result) {
    const int dbCol = findColumnIndex(result, QStringList{QStringLiteral("database")});
    const int tblCol = findColumnIndex(result, QStringList{QStringLiteral("table")});
    const int repCol = findColumnIndex(result, QStringList{QStringLiteral("replica_name")});
    const int posCol = findColumnIndex(result, QStringList{QStringLiteral("position")});
    const int nodeCol = findColumnIndex(result, QStringList{QStringLiteral("node_name")});
    const int typeCol = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int partCol = findColumnIndex(result, QStringList{QStringLiteral("new_part_name")});
    const int triesCol = findColumnIndex(result, QStringList{QStringLiteral("num_tries")});
    const int excCol = findColumnIndex(result, QStringList{QStringLiteral("exception")});
    const int postCol = findColumnIndex(result, QStringList{QStringLiteral("last_postpone_reason")});

    QVector<ClickHouseReplicationQueueEntry> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        ClickHouseReplicationQueueEntry item;
        item.database = stringCell(row, dbCol);
        item.table = stringCell(row, tblCol);
        item.replicaName = stringCell(row, repCol);
        item.position = int64Cell(row, posCol);
        item.nodeName = stringCell(row, nodeCol);
        item.type = stringCell(row, typeCol);
        item.newPartName = stringCell(row, partCol);
        item.numTries = int64Cell(row, triesCol);
        item.exception = stringCell(row, excCol);
        item.lastPostponeReason = stringCell(row, postCol);
        items.append(item);
    }
    return items;
}

QString buildClickHouseClustersSql(const QString &clusterFilter, int limit) {
    ensureSafeOptionalFilter(clusterFilter, trText(QStringLiteral("集群过滤")), kMaxIdentifierLength);
    const int safeLimit = clampLimit(limit, 1, 500);

    QStringList where;
    if (!clusterFilter.trimmed().isEmpty()) {
        where.append(QStringLiteral("cluster = '%1'").arg(escapeQuotedString(clusterFilter.trimmed())));
    }

    return QStringLiteral(
               "SELECT cluster, shard_num, replica_num, host_name, host_address, "
               "port, is_local, errors_count "
               "FROM system.clusters%1 "
               "ORDER BY cluster ASC, shard_num ASC, replica_num ASC "
               "LIMIT %2;")
        .arg(buildWhereClause(where))
        .arg(safeLimit);
}

QVector<ClickHouseClusterNode> parseClickHouseClusters(const QueryResult &result) {
    const int cluCol = findColumnIndex(result, QStringList{QStringLiteral("cluster")});
    const int shardCol = findColumnIndex(result, QStringList{QStringLiteral("shard_num")});
    const int repCol = findColumnIndex(result, QStringList{QStringLiteral("replica_num")});
    const int hostCol = findColumnIndex(result, QStringList{QStringLiteral("host_name")});
    const int addrCol = findColumnIndex(result, QStringList{QStringLiteral("host_address")});
    const int portCol = findColumnIndex(result, QStringList{QStringLiteral("port")});
    const int localCol = findColumnIndex(result, QStringList{QStringLiteral("is_local")});
    const int errCol = findColumnIndex(result, QStringList{QStringLiteral("errors_count")});

    QVector<ClickHouseClusterNode> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        ClickHouseClusterNode item;
        item.cluster = stringCell(row, cluCol);
        item.shardNum = intCell(row, shardCol);
        item.replicaNum = intCell(row, repCol);
        item.hostName = stringCell(row, hostCol);
        item.hostAddress = stringCell(row, addrCol);
        item.port = intCell(row, portCol);
        item.isLocal = boolCell(row, localCol);
        item.errorsCount = int64Cell(row, errCol);
        items.append(item);
    }
    return items;
}

QString buildClickHouseDisksSql(int limit) {
    const int safeLimit = clampLimit(limit, 1, 200);
    return QStringLiteral(
               "SELECT name, path, free_space, total_space, unreserved_space, type, is_read_only "
               "FROM system.disks "
               "ORDER BY name ASC "
               "LIMIT %1;")
        .arg(safeLimit);
}

QVector<ClickHouseDiskInfo> parseClickHouseDisks(const QueryResult &result) {
    const int nameCol = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int pathCol = findColumnIndex(result, QStringList{QStringLiteral("path")});
    const int freeCol = findColumnIndex(result, QStringList{QStringLiteral("free_space")});
    const int totalCol = findColumnIndex(result, QStringList{QStringLiteral("total_space")});
    const int unresCol = findColumnIndex(result, QStringList{QStringLiteral("unreserved_space")});
    const int typeCol = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int roCol = findColumnIndex(result, QStringList{QStringLiteral("is_read_only")});

    QVector<ClickHouseDiskInfo> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        ClickHouseDiskInfo item;
        item.name = stringCell(row, nameCol);
        item.path = stringCell(row, pathCol);
        item.freeSpace = int64Cell(row, freeCol);
        item.totalSpace = int64Cell(row, totalCol);
        item.unreservedSpace = int64Cell(row, unresCol);
        item.type = stringCell(row, typeCol);
        item.isReadOnly = boolCell(row, roCol);
        items.append(item);
    }
    return items;
}

// ---------------------------------------------------------------------------
// 4. Slow Queries & Process Kill (system.query_log / system.processes)
// ---------------------------------------------------------------------------

QString buildClickHouseQueryLogSql(const QString &sortBy,
                                   double minDurationMs,
                                   int limit) {
    if (!std::isfinite(minDurationMs) || minDurationMs < 0.0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小查询耗时必须为非负有限数值")).toStdString());
    }
    const QString key = sortBy.trimmed().toLower();
    QString orderCol;
    if (key.isEmpty() || key == QLatin1String("duration") || key == QLatin1String("query_duration_ms")) {
        orderCol = QStringLiteral("query_duration_ms");
    } else if (key == QLatin1String("memory") || key == QLatin1String("memory_usage")) {
        orderCol = QStringLiteral("memory_usage");
    } else if (key == QLatin1String("read_bytes")) {
        orderCol = QStringLiteral("read_bytes");
    } else {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的慢查询排序字段：%1")).arg(sortBy).toStdString());
    }

    const int safeLimit = clampLimit(limit, 1, 500);
    QStringList where;
    where.append(QStringLiteral("type IN ('QueryFinish', 'ExceptionWhileProcessing')"));
    if (minDurationMs > 0.0) {
        where.append(QStringLiteral("query_duration_ms >= %1").arg(qint64(std::llround(minDurationMs))));
    }

    return QStringLiteral(
               "SELECT query_start_time, query_id, user, query_duration_ms, "
               "read_rows, read_bytes, result_rows, memory_usage, type, query "
               "FROM system.query_log%1 "
               "ORDER BY %2 DESC "
               "LIMIT %3;")
        .arg(buildWhereClause(where), orderCol)
        .arg(safeLimit);
}

QVector<ClickHouseQueryLogEntry> parseClickHouseQueryLog(const QueryResult &result) {
    const int timeCol = findColumnIndex(result, QStringList{QStringLiteral("query_start_time")});
    const int idCol = findColumnIndex(result, QStringList{QStringLiteral("query_id")});
    const int userCol = findColumnIndex(result, QStringList{QStringLiteral("user")});
    const int durCol = findColumnIndex(result, QStringList{QStringLiteral("query_duration_ms")});
    const int rrCol = findColumnIndex(result, QStringList{QStringLiteral("read_rows")});
    const int rbCol = findColumnIndex(result, QStringList{QStringLiteral("read_bytes")});
    const int resCol = findColumnIndex(result, QStringList{QStringLiteral("result_rows")});
    const int memCol = findColumnIndex(result, QStringList{QStringLiteral("memory_usage")});
    const int typeCol = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int qCol = findColumnIndex(result, QStringList{QStringLiteral("query")});

    QVector<ClickHouseQueryLogEntry> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        ClickHouseQueryLogEntry item;
        item.queryStartTime = stringCell(row, timeCol);
        item.queryId = stringCell(row, idCol);
        item.user = stringCell(row, userCol);
        item.queryDurationMs = int64Cell(row, durCol);
        item.readRows = int64Cell(row, rrCol);
        item.readBytes = int64Cell(row, rbCol);
        item.resultRows = int64Cell(row, resCol);
        item.memoryUsage = int64Cell(row, memCol);
        item.type = stringCell(row, typeCol);
        item.query = stringCell(row, qCol);
        items.append(item);
    }
    return items;
}

QString buildClickHouseProcessesSql(int limit) {
    const int safeLimit = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT query_id, user, address, round(elapsed, 3) AS elapsed, "
               "read_rows, read_bytes, memory_usage, peak_memory_usage, is_cancelled, query "
               "FROM system.processes "
               "ORDER BY elapsed DESC "
               "LIMIT %1;")
        .arg(safeLimit);
}

QVector<ClickHouseProcessInfo> parseClickHouseProcesses(const QueryResult &result) {
    const int idCol = findColumnIndex(result, QStringList{QStringLiteral("query_id")});
    const int userCol = findColumnIndex(result, QStringList{QStringLiteral("user")});
    const int addrCol = findColumnIndex(result, QStringList{QStringLiteral("address")});
    const int elapCol = findColumnIndex(result, QStringList{QStringLiteral("elapsed")});
    const int rrCol = findColumnIndex(result, QStringList{QStringLiteral("read_rows")});
    const int rbCol = findColumnIndex(result, QStringList{QStringLiteral("read_bytes")});
    const int memCol = findColumnIndex(result, QStringList{QStringLiteral("memory_usage")});
    const int peakCol = findColumnIndex(result, QStringList{QStringLiteral("peak_memory_usage")});
    const int cancelCol = findColumnIndex(result, QStringList{QStringLiteral("is_cancelled")});
    const int qCol = findColumnIndex(result, QStringList{QStringLiteral("query")});

    QVector<ClickHouseProcessInfo> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        ClickHouseProcessInfo item;
        item.queryId = stringCell(row, idCol);
        item.user = stringCell(row, userCol);
        item.address = stringCell(row, addrCol);
        item.elapsed = doubleCell(row, elapCol);
        item.readRows = int64Cell(row, rrCol);
        item.readBytes = int64Cell(row, rbCol);
        item.memoryUsage = int64Cell(row, memCol);
        item.peakMemoryUsage = int64Cell(row, peakCol);
        item.isCancelled = boolCell(row, cancelCol);
        item.query = stringCell(row, qCol);
        items.append(item);
    }
    return items;
}

QString buildClickHouseDbaKillQuerySql(const QString &queryId, bool sync) {
    QString sql = QStringLiteral("KILL QUERY WHERE query_id = %1").arg(quoteClickHouseQueryId(queryId));
    if (sync)
        sql += QStringLiteral(" SYNC");
    sql += QLatin1Char(';');
    return sql;
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeClickHouseDbaSql(const ConnectionProfile &profile,
                                    const QString &sql,
                                    const Cancellation &cancel,
                                    QueryLimits limits) {
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

QVector<ClickHousePartSummary> fetchClickHousePartsSummary(
    const ConnectionProfile &profile,
    const QString &database,
    const QString &table,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildClickHousePartsSummarySql(database, table, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseClickHousePartsSummary(res);
}

QVector<ClickHouseMergeInfo> fetchClickHouseMerges(
    const ConnectionProfile &profile,
    const QString &database,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildClickHouseMergesSql(database, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseClickHouseDbaMerges(res);
}

QVector<ClickHouseMutationInfo> fetchClickHouseMutations(
    const ConnectionProfile &profile,
    const QString &database,
    bool onlyIncomplete,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildClickHouseMutationsSql(database, onlyIncomplete, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseClickHouseDbaMutations(res);
}

QVector<ClickHouseReplicaInfo> fetchClickHouseReplicas(
    const ConnectionProfile &profile,
    const QString &database,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildClickHouseDbaReplicasSql(database, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseClickHouseDbaReplicas(res);
}

QVector<ClickHouseReplicationQueueEntry> fetchClickHouseReplicationQueue(
    const ConnectionProfile &profile,
    const QString &database,
    const QString &table,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildClickHouseReplicationQueueSql(database, table, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseClickHouseReplicationQueue(res);
}

QVector<ClickHouseClusterNode> fetchClickHouseClusters(
    const ConnectionProfile &profile,
    const QString &clusterFilter,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildClickHouseClustersSql(clusterFilter, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseClickHouseClusters(res);
}

QVector<ClickHouseDiskInfo> fetchClickHouseDisks(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildClickHouseDisksSql(limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseClickHouseDisks(res);
}

QVector<ClickHouseQueryLogEntry> fetchClickHouseQueryLog(
    const ConnectionProfile &profile,
    const QString &sortBy,
    double minDurationMs,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildClickHouseQueryLogSql(sortBy, minDurationMs, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseClickHouseQueryLog(res);
}

QVector<ClickHouseProcessInfo> fetchClickHouseProcesses(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildClickHouseProcessesSql(limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseClickHouseProcesses(res);
}

} // namespace quesail
