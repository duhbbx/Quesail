// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/saphana_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QMetaType>
#include <QRegularExpression>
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

QueryLimits defaultDbaLimits() {
    return QueryLimits{kDefaultDbaMaxRows, kDefaultDbaMaxBytes, kDefaultDbaMaxCellBytes};
}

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

QString quoteStringLiteral(const QString &value, const QString &label, bool allowNewlines = false) {
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    QString escaped = value;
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

qint64 int64Cell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d)) ? static_cast<qint64>(d) : 0;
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
           s == QLatin1String("1") || s == QLatin1String("on") ||
           s == QLatin1String("t");
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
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
            err.error = trText(QStringLiteral("无法创建 SAP HANA 数据库会话"));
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
        err.error = trText(QStringLiteral("执行 SAP HANA DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

QString normalizeBackupEntryType(const QString &raw) {
    const QString lower = raw.trimmed().toLower();
    if (lower.isEmpty() || lower == QLatin1String("all"))
        return {};
    if (lower == QLatin1String("complete data backup") ||
        lower == QLatin1String("incremental data backup") ||
        lower == QLatin1String("differential data backup") ||
        lower == QLatin1String("log backup") ||
        lower == QLatin1String("data snapshot")) {
        return lower;
    }
    throw std::runtime_error(
        trText(QStringLiteral("不支持的备份类型过滤值：%1")).arg(raw.trimmed()).toStdString());
}

QString validateBackupPrefix(const QString &filePrefix) {
    const QString trimmed = filePrefix.trimmed();
    ensureValidSingleLine(trimmed, trText(QStringLiteral("备份文件前缀")), true);
    if (int(trimmed.size()) > 256) {
        throw std::runtime_error(
            trText(QStringLiteral("备份文件前缀长度不能超过 256 个字符")).toStdString());
    }
    ensureSapHanaNoCredentials(trimmed, trText(QStringLiteral("备份文件前缀")));
    if (trimmed.contains(QLatin1Char(';'))) {
        throw std::runtime_error(
            trText(QStringLiteral("备份文件前缀不能包含分号")).toStdString());
    }
    return trimmed;
}

QString buildBackupCommandSql(const QString &keywordPrefix,
                              const QString &filePrefix,
                              const QString &comment,
                              bool asynchronous) {
    const QString cleanPrefix = validateBackupPrefix(filePrefix);
    const QString cleanComment = comment.trimmed();
    if (!cleanComment.isEmpty()) {
        ensureValidSingleLine(cleanComment, trText(QStringLiteral("备份备注")), false);
        ensureSapHanaNoCredentials(cleanComment, trText(QStringLiteral("备份备注")));
        if (cleanComment.contains(QLatin1Char(';'))) {
            throw std::runtime_error(
                trText(QStringLiteral("备份备注不能包含分号")).toStdString());
        }
    }

    QString sql = keywordPrefix + QStringLiteral(" USING FILE (") +
                  quoteStringLiteral(cleanPrefix, trText(QStringLiteral("备份文件前缀"))) +
                  QLatin1Char(')');
    if (!cleanComment.isEmpty()) {
        sql += QStringLiteral(" COMMENT ") +
               quoteStringLiteral(cleanComment, trText(QStringLiteral("备份备注")));
    }
    if (asynchronous) {
        sql += QStringLiteral(" ASYNCHRONOUS");
    }
    sql += QLatin1Char(';');
    return sql;
}

void ensurePositiveConnectionId(qint64 connectionId) {
    if (connectionId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("会话 ID (CONNECTION_ID) 必须为正整数")).toStdString());
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Identifier Validation, Quoting & Safety Guards
// ---------------------------------------------------------------------------

QString quoteSapHanaIdentifier(const QString &identifier, const QString &label) {
    const QString displayLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = identifier.trimmed();
    ensureValidSingleLine(trimmed, displayLabel, true);
    if (int(trimmed.size()) > 127) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度不能超过 127 个字符")).arg(displayLabel).toStdString());
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

bool containsSapHanaCredentialKeyword(const QString &text) {
    static const QRegularExpression kCredRe(
        QStringLiteral("(?:^|[^A-Za-z0-9])(?:password|passwd|identified\\s+by|secret_?key|access_?key|"
                       "client_?secret|api_?key|private_?key|credentials?|pse_password|"
                       "auth_?token|bearer)(?:$|[^A-Za-z0-9])"),
        QRegularExpression::CaseInsensitiveOption);
    return kCredRe.match(text).hasMatch();
}

void ensureSapHanaNoCredentials(const QString &text, const QString &label) {
    if (containsSapHanaCredentialKeyword(text)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不允许包含凭据或密码关键字")).arg(label).toStdString());
    }
}

// ---------------------------------------------------------------------------
// 1. Memory & Service Watermarks
// ---------------------------------------------------------------------------

QString buildSapHanaServiceMemorySql(int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT HOST, PORT, SERVICE_NAME, "
               "EFFECTIVE_ALLOCATION_LIMIT, ALLOCATION_LIMIT, "
               "TOTAL_MEMORY_USED_SIZE, HEAP_MEMORY_USED_SIZE, "
               "SHARED_MEMORY_USED_SIZE, CODE_SIZE, STACK_SIZE, "
               "TOTAL_MEMORY_USED_PEAK_SIZE, "
               "CASE WHEN EFFECTIVE_ALLOCATION_LIMIT > 0 "
               "THEN ROUND(TOTAL_MEMORY_USED_SIZE * 100.0 / EFFECTIVE_ALLOCATION_LIMIT, 2) "
               "ELSE 0 END AS EFFECTIVE_PCT "
               "FROM SYS.M_SERVICE_MEMORY "
               "ORDER BY TOTAL_MEMORY_USED_SIZE DESC "
               "LIMIT %1;")
        .arg(boundedLimit);
}

QVector<SapHanaServiceMemoryInfo> parseSapHanaServiceMemory(const QueryResult &result) {
    QVector<SapHanaServiceMemoryInfo> out;
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host")});
    const int iPort = findColumnIndex(result, QStringList{QStringLiteral("port")});
    const int iService = findColumnIndex(result, QStringList{QStringLiteral("service_name")});
    const int iEffLimit = findColumnIndex(result, QStringList{QStringLiteral("effective_allocation_limit")});
    const int iAllocLimit = findColumnIndex(result, QStringList{QStringLiteral("allocation_limit")});
    const int iTotalUsed = findColumnIndex(result, QStringList{QStringLiteral("total_memory_used_size")});
    const int iHeapUsed = findColumnIndex(result, QStringList{QStringLiteral("heap_memory_used_size")});
    const int iSharedUsed = findColumnIndex(result, QStringList{QStringLiteral("shared_memory_used_size")});
    const int iCodeSize = findColumnIndex(result, QStringList{QStringLiteral("code_size")});
    const int iStackSize = findColumnIndex(result, QStringList{QStringLiteral("stack_size")});
    const int iPeak = findColumnIndex(result, QStringList{QStringLiteral("total_memory_used_peak_size")});
    const int iEffPct = findColumnIndex(result, QStringList{QStringLiteral("effective_pct")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SapHanaServiceMemoryInfo info;
        info.host = stringCell(row, iHost);
        info.port = intCell(row, iPort);
        info.serviceName = stringCell(row, iService);
        info.effectiveAllocationLimit = int64Cell(row, iEffLimit);
        info.allocationLimit = int64Cell(row, iAllocLimit);
        info.totalMemoryUsedSize = int64Cell(row, iTotalUsed);
        info.heapMemoryUsedSize = int64Cell(row, iHeapUsed);
        info.sharedMemoryUsedSize = int64Cell(row, iSharedUsed);
        info.codeSize = int64Cell(row, iCodeSize);
        info.stackSize = int64Cell(row, iStackSize);
        info.totalMemoryUsedPeakSize = int64Cell(row, iPeak);
        if (iEffPct >= 0) {
            info.effectivePct = doubleCell(row, iEffPct);
        } else if (info.effectiveAllocationLimit > 0) {
            info.effectivePct = (double(info.totalMemoryUsedSize) * 100.0) / double(info.effectiveAllocationLimit);
        }
        out.append(info);
    }
    return out;
}

QString buildSapHanaHostResourceSql(int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT r.HOST, r.SNAPSHOT_TIME, "
               "r.USED_PHYSICAL_MEMORY, r.FREE_PHYSICAL_MEMORY, "
               "r.ALLOCATION_LIMIT, r.INSTANCE_TOTAL_MEMORY_USED_SIZE, "
               "r.TOTAL_CPU_USER_TIME, r.TOTAL_CPU_SYSTEM_TIME, r.TOTAL_CPU_IDLE_TIME, "
               "r.OPEN_FILE_COUNT, "
               "COALESCE(d.TOTAL_DISK_SIZE, 0) AS TOTAL_DISK_SIZE, "
               "COALESCE(d.USED_DISK_SIZE, 0) AS USED_DISK_SIZE "
               "FROM SYS.M_HOST_RESOURCE_UTILIZATION r "
               "LEFT JOIN ("
               "SELECT HOST, SUM(TOTAL_SIZE) AS TOTAL_DISK_SIZE, SUM(USED_SIZE) AS USED_DISK_SIZE "
               "FROM SYS.M_DISK_USAGE GROUP BY HOST"
               ") d ON d.HOST = r.HOST "
               "ORDER BY r.HOST "
               "LIMIT %1;")
        .arg(boundedLimit);
}

QVector<SapHanaHostResourceInfo> parseSapHanaHostResource(const QueryResult &result) {
    QVector<SapHanaHostResourceInfo> out;
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host")});
    const int iSnap = findColumnIndex(result, QStringList{QStringLiteral("snapshot_time")});
    const int iUsedMem = findColumnIndex(result, QStringList{QStringLiteral("used_physical_memory")});
    const int iFreeMem = findColumnIndex(result, QStringList{QStringLiteral("free_physical_memory")});
    const int iAllocLimit = findColumnIndex(result, QStringList{QStringLiteral("allocation_limit")});
    const int iInstUsed = findColumnIndex(result, QStringList{QStringLiteral("instance_total_memory_used_size")});
    const int iCpuPct = findColumnIndex(result, QStringList{QStringLiteral("cpu_pct"), QStringLiteral("cpu_utilization")});
    const int iCpuUser = findColumnIndex(result, QStringList{QStringLiteral("total_cpu_user_time")});
    const int iCpuSys = findColumnIndex(result, QStringList{QStringLiteral("total_cpu_system_time")});
    const int iCpuIdle = findColumnIndex(result, QStringList{QStringLiteral("total_cpu_idle_time")});
    const int iMemPct = findColumnIndex(result, QStringList{QStringLiteral("mem_pct")});
    const int iTotalDisk = findColumnIndex(result, QStringList{QStringLiteral("total_disk_size"), QStringLiteral("disk_total_size")});
    const int iUsedDisk = findColumnIndex(result, QStringList{QStringLiteral("used_disk_size"), QStringLiteral("disk_used_size")});
    const int iDiskPct = findColumnIndex(result, QStringList{QStringLiteral("disk_pct")});
    const int iOpenFiles = findColumnIndex(result, QStringList{QStringLiteral("open_file_count")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SapHanaHostResourceInfo info;
        info.host = stringCell(row, iHost);
        info.snapshotTime = stringCell(row, iSnap);
        info.usedPhysicalMemory = int64Cell(row, iUsedMem);
        info.freePhysicalMemory = int64Cell(row, iFreeMem);
        info.allocationLimit = int64Cell(row, iAllocLimit);
        info.instanceTotalMemoryUsedSize = int64Cell(row, iInstUsed);
        info.totalDiskSize = int64Cell(row, iTotalDisk);
        info.usedDiskSize = int64Cell(row, iUsedDisk);
        info.openFileCount = int64Cell(row, iOpenFiles);

        if (iCpuPct >= 0) {
            info.cpuPct = doubleCell(row, iCpuPct);
        } else if (iCpuUser >= 0 || iCpuSys >= 0 || iCpuIdle >= 0) {
            const double busy = doubleCell(row, iCpuUser) + doubleCell(row, iCpuSys);
            const double total = busy + doubleCell(row, iCpuIdle);
            if (total > 0.0)
                info.cpuPct = (busy * 100.0) / total;
        }

        if (iMemPct >= 0) {
            info.memPct = doubleCell(row, iMemPct);
        } else {
            const double totalMem = double(info.usedPhysicalMemory) + double(info.freePhysicalMemory);
            if (totalMem > 0.0)
                info.memPct = (double(info.usedPhysicalMemory) * 100.0) / totalMem;
        }

        if (iDiskPct >= 0) {
            info.diskPct = doubleCell(row, iDiskPct);
        } else if (info.totalDiskSize > 0) {
            info.diskPct = (double(info.usedDiskSize) * 100.0) / double(info.totalDiskSize);
        }

        out.append(info);
    }
    return out;
}

QString buildSapHanaDatabaseOverviewSql() {
    return QStringLiteral(
        "SELECT DATABASE_NAME, DESCRIPTION, ACTIVE_STATUS, ACTIVE_STATUS_DETAILS, "
        "OS_USER, OS_GROUP, RESTART_MODE, FALLIBLE "
        "FROM SYS.M_DATABASE "
        "ORDER BY DATABASE_NAME;");
}

QVector<SapHanaDatabaseInfo> parseSapHanaDatabaseOverview(const QueryResult &result) {
    QVector<SapHanaDatabaseInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("database_name")});
    const int iDesc = findColumnIndex(result, QStringList{QStringLiteral("description")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("active_status")});
    const int iDetails = findColumnIndex(result, QStringList{QStringLiteral("active_status_details")});
    const int iOsUser = findColumnIndex(result, QStringList{QStringLiteral("os_user")});
    const int iOsGroup = findColumnIndex(result, QStringList{QStringLiteral("os_group")});
    const int iRestart = findColumnIndex(result, QStringList{QStringLiteral("restart_mode")});
    const int iFallible = findColumnIndex(result, QStringList{QStringLiteral("fallible")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SapHanaDatabaseInfo info;
        info.databaseName = stringCell(row, iName);
        info.description = stringCell(row, iDesc);
        info.activeStatus = stringCell(row, iStatus);
        info.activeStatusDetails = stringCell(row, iDetails);
        info.osUser = stringCell(row, iOsUser);
        info.osGroup = stringCell(row, iOsGroup);
        info.restartMode = stringCell(row, iRestart);
        info.fallible = boolCell(row, iFallible);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Column Store Tables & Delta Merge
// ---------------------------------------------------------------------------

QString buildSapHanaCsTablesSql(const QString &schemaFilter,
                                const QString &tableFilter,
                                int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    QStringList predicates;
    const QString cleanSchema = schemaFilter.trimmed();
    if (!cleanSchema.isEmpty()) {
        predicates.append(
            QStringLiteral("SCHEMA_NAME = %1")
                .arg(quoteStringLiteral(cleanSchema, trText(QStringLiteral("Schema 过滤")))));
    }
    const QString cleanTable = tableFilter.trimmed();
    if (!cleanTable.isEmpty()) {
        predicates.append(
            QStringLiteral("TABLE_NAME = %1")
                .arg(quoteStringLiteral(cleanTable, trText(QStringLiteral("表名过滤")))));
    }

    QString sql = QStringLiteral(
        "SELECT SCHEMA_NAME, TABLE_NAME, HOST, PORT, PART_ID, "
        "MEMORY_SIZE_IN_TOTAL, MEMORY_SIZE_IN_MAIN, MEMORY_SIZE_IN_DELTA, "
        "RECORD_COUNT, RAW_RECORD_COUNT_IN_MAIN, RAW_RECORD_COUNT_IN_DELTA, "
        "CASE WHEN MEMORY_SIZE_IN_TOTAL > 0 "
        "THEN ROUND(MEMORY_SIZE_IN_DELTA * 100.0 / MEMORY_SIZE_IN_TOTAL, 2) "
        "ELSE 0 END AS DELTA_RATIO_PCT, "
        "LOADED, LAST_MERGE_TIME "
        "FROM SYS.M_CS_TABLES");
    if (!predicates.isEmpty())
        sql += QStringLiteral(" WHERE ") + predicates.join(QStringLiteral(" AND "));
    sql += QStringLiteral(" ORDER BY MEMORY_SIZE_IN_DELTA DESC, MEMORY_SIZE_IN_TOTAL DESC LIMIT %1;")
               .arg(boundedLimit);
    return sql;
}

QVector<SapHanaCsTableInfo> parseSapHanaCsTables(const QueryResult &result) {
    QVector<SapHanaCsTableInfo> out;
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("table_name")});
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host")});
    const int iPort = findColumnIndex(result, QStringList{QStringLiteral("port")});
    const int iPartId = findColumnIndex(result, QStringList{QStringLiteral("part_id")});
    const int iMemTotal = findColumnIndex(result, QStringList{QStringLiteral("memory_size_in_total")});
    const int iMemMain = findColumnIndex(result, QStringList{QStringLiteral("memory_size_in_main")});
    const int iMemDelta = findColumnIndex(result, QStringList{QStringLiteral("memory_size_in_delta")});
    const int iRecTotal = findColumnIndex(result, QStringList{QStringLiteral("record_count")});
    const int iRecMain = findColumnIndex(result, QStringList{QStringLiteral("raw_record_count_in_main")});
    const int iRecDelta = findColumnIndex(result, QStringList{QStringLiteral("raw_record_count_in_delta")});
    const int iDeltaPct = findColumnIndex(result, QStringList{QStringLiteral("delta_ratio_pct")});
    const int iLoaded = findColumnIndex(result, QStringList{QStringLiteral("loaded")});
    const int iLastMerge = findColumnIndex(result, QStringList{QStringLiteral("last_merge_time")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SapHanaCsTableInfo info;
        info.schemaName = stringCell(row, iSchema);
        info.tableName = stringCell(row, iTable);
        info.host = stringCell(row, iHost);
        info.port = intCell(row, iPort);
        info.partId = intCell(row, iPartId);
        info.memorySizeInTotal = int64Cell(row, iMemTotal);
        info.memorySizeInMain = int64Cell(row, iMemMain);
        info.memorySizeInDelta = int64Cell(row, iMemDelta);
        info.recordCount = int64Cell(row, iRecTotal);
        info.rawRecordCountInMain = int64Cell(row, iRecMain);
        info.rawRecordCountInDelta = int64Cell(row, iRecDelta);
        info.loaded = stringCell(row, iLoaded);
        info.lastMergeTime = stringCell(row, iLastMerge);
        if (iDeltaPct >= 0) {
            info.deltaRatioPct = doubleCell(row, iDeltaPct);
        } else if (info.memorySizeInTotal > 0) {
            info.deltaRatioPct = (double(info.memorySizeInDelta) * 100.0) / double(info.memorySizeInTotal);
        }
        out.append(info);
    }
    return out;
}

QString buildSapHanaDeltaMergeStatsSql(const QString &schemaFilter,
                                       const QString &tableFilter,
                                       bool onlyFailures,
                                       int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    QStringList predicates;
    const QString cleanSchema = schemaFilter.trimmed();
    if (!cleanSchema.isEmpty()) {
        predicates.append(
            QStringLiteral("SCHEMA_NAME = %1")
                .arg(quoteStringLiteral(cleanSchema, trText(QStringLiteral("Schema 过滤")))));
    }
    const QString cleanTable = tableFilter.trimmed();
    if (!cleanTable.isEmpty()) {
        predicates.append(
            QStringLiteral("TABLE_NAME = %1")
                .arg(quoteStringLiteral(cleanTable, trText(QStringLiteral("表名过滤")))));
    }
    if (onlyFailures) {
        predicates.append(QStringLiteral("SUCCESS = 'FALSE'"));
    }

    QString sql = QStringLiteral(
        "SELECT SCHEMA_NAME, TABLE_NAME, PART_ID, TYPE, MOTIVATION, "
        "START_TIME, EXECUTION_TIME, SUCCESS, MERGED_DELTA_RECORDS, "
        "MEMORY_MERGE, ERROR_DESCRIPTION "
        "FROM SYS.M_DELTA_MERGE_STATISTICS");
    if (!predicates.isEmpty())
        sql += QStringLiteral(" WHERE ") + predicates.join(QStringLiteral(" AND "));
    sql += QStringLiteral(" ORDER BY START_TIME DESC LIMIT %1;").arg(boundedLimit);
    return sql;
}

QVector<SapHanaDeltaMergeStatInfo> parseSapHanaDeltaMergeStats(const QueryResult &result) {
    QVector<SapHanaDeltaMergeStatInfo> out;
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("table_name")});
    const int iPartId = findColumnIndex(result, QStringList{QStringLiteral("part_id")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iMotivation = findColumnIndex(result, QStringList{QStringLiteral("motivation")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("start_time")});
    const int iExecMs = findColumnIndex(result, QStringList{QStringLiteral("execution_time")});
    const int iSuccess = findColumnIndex(result, QStringList{QStringLiteral("success")});
    const int iMerged = findColumnIndex(result, QStringList{QStringLiteral("merged_delta_records")});
    const int iMemMerge = findColumnIndex(result, QStringList{QStringLiteral("memory_merge")});
    const int iErrDesc = findColumnIndex(result, QStringList{QStringLiteral("error_description")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SapHanaDeltaMergeStatInfo info;
        info.schemaName = stringCell(row, iSchema);
        info.tableName = stringCell(row, iTable);
        info.partId = intCell(row, iPartId);
        info.type = stringCell(row, iType);
        info.motivation = stringCell(row, iMotivation);
        info.startTime = stringCell(row, iStart);
        info.executionTimeMs = int64Cell(row, iExecMs);
        info.success = boolCell(row, iSuccess);
        info.mergedDeltaRecords = int64Cell(row, iMerged);
        info.memoryMerge = boolCell(row, iMemMerge);
        info.errorDescription = stringCell(row, iErrDesc);
        out.append(info);
    }
    return out;
}

QString buildSapHanaMergeDeltaSql(const QString &schemaName,
                                  const QString &tableName,
                                  bool memoryMerge,
                                  bool forceMerge) {
    const QString qualified = quoteSapHanaIdentifier(schemaName, trText(QStringLiteral("Schema 名"))) +
                              QLatin1Char('.') +
                              quoteSapHanaIdentifier(tableName, trText(QStringLiteral("表名")));
    QStringList params;
    if (memoryMerge)
        params.append(QStringLiteral("'MEMORY_MERGE' = 'ON'"));
    if (forceMerge)
        params.append(QStringLiteral("'FORCE_MERGE' = 'ON'"));

    QString sql = QStringLiteral("MERGE DELTA OF ") + qualified;
    if (!params.isEmpty())
        sql += QStringLiteral(" WITH PARAMETERS (") + params.join(QStringLiteral(", ")) + QLatin1Char(')');
    sql += QLatin1Char(';');
    return sql;
}

QString buildSapHanaUnloadTableSql(const QString &schemaName, const QString &tableName) {
    const QString qualified = quoteSapHanaIdentifier(schemaName, trText(QStringLiteral("Schema 名"))) +
                              QLatin1Char('.') +
                              quoteSapHanaIdentifier(tableName, trText(QStringLiteral("表名")));
    return QStringLiteral("UNLOAD ") + qualified + QLatin1Char(';');
}

QString buildSapHanaLoadTableSql(const QString &schemaName, const QString &tableName) {
    const QString qualified = quoteSapHanaIdentifier(schemaName, trText(QStringLiteral("Schema 名"))) +
                              QLatin1Char('.') +
                              quoteSapHanaIdentifier(tableName, trText(QStringLiteral("表名")));
    return QStringLiteral("LOAD ") + qualified + QStringLiteral(" ALL;");
}

// ---------------------------------------------------------------------------
// 3. Blocked Transactions & Expensive SQL
// ---------------------------------------------------------------------------

QString buildSapHanaBlockedTransactionsSql(int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT BLOCKED_CONNECTION_ID, BLOCKED_TRANSACTION_ID, "
               "BLOCKED_UPDATE_TRANSACTION_ID, BLOCKED_HOST, BLOCKED_PORT, "
               "LOCK_OWNER_CONNECTION_ID, LOCK_OWNER_TRANSACTION_ID, "
               "LOCK_OWNER_UPDATE_TRANSACTION_ID, LOCK_TYPE, LOCK_MODE, "
               "WAITING_SCHEMA_NAME, WAITING_OBJECT_NAME, WAITING_RECORD_ID, "
               "BLOCKED_TIME, "
               "SECONDS_BETWEEN(BLOCKED_TIME, CURRENT_TIMESTAMP) AS WAIT_SECONDS "
               "FROM SYS.M_BLOCKED_TRANSACTIONS "
               "ORDER BY BLOCKED_TIME ASC "
               "LIMIT %1;")
        .arg(boundedLimit);
}

QVector<SapHanaBlockedTxInfo> parseSapHanaBlockedTransactions(const QueryResult &result) {
    QVector<SapHanaBlockedTxInfo> out;
    const int iBlockedConn = findColumnIndex(result, QStringList{QStringLiteral("blocked_connection_id")});
    const int iBlockedTx = findColumnIndex(result, QStringList{QStringLiteral("blocked_transaction_id")});
    const int iBlockedUpd = findColumnIndex(result, QStringList{QStringLiteral("blocked_update_transaction_id")});
    const int iBlockedHost = findColumnIndex(result, QStringList{QStringLiteral("blocked_host")});
    const int iBlockedPort = findColumnIndex(result, QStringList{QStringLiteral("blocked_port")});
    const int iOwnerConn = findColumnIndex(result, QStringList{QStringLiteral("lock_owner_connection_id")});
    const int iOwnerTx = findColumnIndex(result, QStringList{QStringLiteral("lock_owner_transaction_id")});
    const int iOwnerUpd = findColumnIndex(result, QStringList{QStringLiteral("lock_owner_update_transaction_id")});
    const int iLockType = findColumnIndex(result, QStringList{QStringLiteral("lock_type")});
    const int iLockMode = findColumnIndex(result, QStringList{QStringLiteral("lock_mode")});
    const int iWaitSchema = findColumnIndex(result, QStringList{QStringLiteral("waiting_schema_name")});
    const int iWaitObj = findColumnIndex(result, QStringList{QStringLiteral("waiting_object_name")});
    const int iWaitRec = findColumnIndex(result, QStringList{QStringLiteral("waiting_record_id")});
    const int iBlockedTime = findColumnIndex(result, QStringList{QStringLiteral("blocked_time")});
    const int iWaitSec = findColumnIndex(result, QStringList{QStringLiteral("wait_seconds")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SapHanaBlockedTxInfo info;
        info.blockedConnectionId = int64Cell(row, iBlockedConn);
        info.blockedTransactionId = int64Cell(row, iBlockedTx);
        info.blockedUpdateTransactionId = int64Cell(row, iBlockedUpd);
        info.blockedHost = stringCell(row, iBlockedHost);
        info.blockedPort = intCell(row, iBlockedPort);
        info.lockOwnerConnectionId = int64Cell(row, iOwnerConn);
        info.lockOwnerTransactionId = int64Cell(row, iOwnerTx);
        info.lockOwnerUpdateTransactionId = int64Cell(row, iOwnerUpd);
        info.lockType = stringCell(row, iLockType);
        info.lockMode = stringCell(row, iLockMode);
        info.waitingSchemaName = stringCell(row, iWaitSchema);
        info.waitingObjectName = stringCell(row, iWaitObj);
        info.waitingRecordId = stringCell(row, iWaitRec);
        info.blockedTime = stringCell(row, iBlockedTime);
        info.waitSeconds = doubleCell(row, iWaitSec);
        out.append(info);
    }
    return out;
}

QString buildSapHanaExpensiveStatementsSql(const QString &schemaFilter,
                                          double minDurationMs,
                                          int limit) {
    if (!std::isfinite(minDurationMs) || minDurationMs < 0.0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小耗时阈值必须为非负有限数值")).toStdString());
    }
    const int boundedLimit = clampLimit(limit, 1, 500);
    QStringList predicates;
    const QString cleanSchema = schemaFilter.trimmed();
    if (!cleanSchema.isEmpty()) {
        predicates.append(
            QStringLiteral("SCHEMA_NAME = %1")
                .arg(quoteStringLiteral(cleanSchema, trText(QStringLiteral("Schema 过滤")))));
    }
    if (minDurationMs > 0.0) {
        const qint64 minMicrosec = static_cast<qint64>(std::llround(minDurationMs * 1000.0));
        predicates.append(QStringLiteral("DURATION_MICROSEC >= %1").arg(minMicrosec));
    }

    QString sql = QStringLiteral(
        "SELECT STATEMENT_HASH, CONNECTION_ID, TRANSACTION_ID, USER_NAME, "
        "SCHEMA_NAME, OPERATION, DURATION_MICROSEC, "
        "ROUND(DURATION_MICROSEC / 1000.0, 2) AS DURATION_MS, "
        "MEMORY_SIZE, RECORDS, CPU_TIME, START_TIME, "
        "LEFT(TO_NVARCHAR(STATEMENT_STRING), 500) AS STATEMENT_STRING, ERROR_CODE "
        "FROM SYS.M_EXPENSIVE_STATEMENTS");
    if (!predicates.isEmpty())
        sql += QStringLiteral(" WHERE ") + predicates.join(QStringLiteral(" AND "));
    sql += QStringLiteral(" ORDER BY DURATION_MICROSEC DESC LIMIT %1;").arg(boundedLimit);
    return sql;
}

QVector<SapHanaExpensiveSqlInfo> parseSapHanaExpensiveStatements(const QueryResult &result) {
    QVector<SapHanaExpensiveSqlInfo> out;
    const int iHash = findColumnIndex(result, QStringList{QStringLiteral("statement_hash")});
    const int iConnId = findColumnIndex(result, QStringList{QStringLiteral("connection_id")});
    const int iTxId = findColumnIndex(result, QStringList{QStringLiteral("transaction_id")});
    const int iUser = findColumnIndex(result, QStringList{QStringLiteral("user_name")});
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int iOp = findColumnIndex(result, QStringList{QStringLiteral("operation")});
    const int iDurUs = findColumnIndex(result, QStringList{QStringLiteral("duration_microsec")});
    const int iDurMs = findColumnIndex(result, QStringList{QStringLiteral("duration_ms")});
    const int iMem = findColumnIndex(result, QStringList{QStringLiteral("memory_size")});
    const int iRecords = findColumnIndex(result, QStringList{QStringLiteral("records")});
    const int iCpuUs = findColumnIndex(result, QStringList{QStringLiteral("cpu_time"), QStringLiteral("cpu_time_microsec")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("start_time")});
    const int iSql = findColumnIndex(result, QStringList{QStringLiteral("statement_string")});
    const int iErrCode = findColumnIndex(result, QStringList{QStringLiteral("error_code")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SapHanaExpensiveSqlInfo info;
        info.statementHash = stringCell(row, iHash);
        info.connectionId = int64Cell(row, iConnId);
        info.transactionId = int64Cell(row, iTxId);
        info.userName = stringCell(row, iUser);
        info.schemaName = stringCell(row, iSchema);
        info.operation = stringCell(row, iOp);
        info.durationMicrosec = int64Cell(row, iDurUs);
        info.durationMs = (iDurMs >= 0) ? doubleCell(row, iDurMs) : (double(info.durationMicrosec) / 1000.0);
        info.memorySize = int64Cell(row, iMem);
        info.records = int64Cell(row, iRecords);
        info.cpuTimeMicrosec = int64Cell(row, iCpuUs);
        info.startTime = stringCell(row, iStart);
        info.statementString = stringCell(row, iSql);
        info.errorCode = intCell(row, iErrCode);
        out.append(info);
    }
    return out;
}

QString buildSapHanaCancelSessionSql(qint64 connectionId) {
    ensurePositiveConnectionId(connectionId);
    return QStringLiteral("ALTER SYSTEM CANCEL SESSION '%1';").arg(connectionId);
}

QString buildSapHanaDisconnectSessionSql(qint64 connectionId) {
    ensurePositiveConnectionId(connectionId);
    return QStringLiteral("ALTER SYSTEM DISCONNECT SESSION '%1';").arg(connectionId);
}

// ---------------------------------------------------------------------------
// 4. Backup Catalog & Script Wizard
// ---------------------------------------------------------------------------

QString buildSapHanaBackupCatalogSql(const QString &entryTypeFilter, int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    const QString normalizedType = normalizeBackupEntryType(entryTypeFilter);
    QString sql = QStringLiteral(
        "SELECT c.BACKUP_ID, c.ENTRY_TYPE_NAME, c.BACKUP_DESTINATION_TYPE, "
        "c.STATE_NAME, c.SYS_START_TIME, c.SYS_END_TIME, "
        "COALESCE(f.SIZE_BYTES, 0) AS SIZE_BYTES, c.COMMENT, c.MESSAGE "
        "FROM SYS.M_BACKUP_CATALOG c "
        "LEFT JOIN ("
        "SELECT BACKUP_ID, SUM(BACKUP_SIZE) AS SIZE_BYTES "
        "FROM SYS.M_BACKUP_CATALOG_FILES GROUP BY BACKUP_ID"
        ") f ON f.BACKUP_ID = c.BACKUP_ID");
    if (!normalizedType.isEmpty()) {
        sql += QStringLiteral(" WHERE LOWER(c.ENTRY_TYPE_NAME) = %1")
                   .arg(quoteStringLiteral(normalizedType, trText(QStringLiteral("备份类型"))));
    }
    sql += QStringLiteral(" ORDER BY c.SYS_START_TIME DESC LIMIT %1;").arg(boundedLimit);
    return sql;
}

QVector<SapHanaBackupCatalogInfo> parseSapHanaBackupCatalog(const QueryResult &result) {
    QVector<SapHanaBackupCatalogInfo> out;
    const int iBackupId = findColumnIndex(result, QStringList{QStringLiteral("backup_id")});
    const int iEntryType = findColumnIndex(result, QStringList{QStringLiteral("entry_type_name")});
    const int iDestType = findColumnIndex(result, QStringList{QStringLiteral("backup_destination_type")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state_name")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("sys_start_time"), QStringLiteral("utc_start_time")});
    const int iEnd = findColumnIndex(result, QStringList{QStringLiteral("sys_end_time"), QStringLiteral("utc_end_time")});
    const int iSize = findColumnIndex(result, QStringList{QStringLiteral("size_bytes"), QStringLiteral("backup_size")});
    const int iComment = findColumnIndex(result, QStringList{QStringLiteral("comment")});
    const int iMessage = findColumnIndex(result, QStringList{QStringLiteral("message")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SapHanaBackupCatalogInfo info;
        info.backupId = int64Cell(row, iBackupId);
        info.entryTypeName = stringCell(row, iEntryType);
        info.backupDestinationType = stringCell(row, iDestType);
        info.stateName = stringCell(row, iState);
        info.sysStartTime = stringCell(row, iStart);
        info.sysEndTime = stringCell(row, iEnd);
        info.sizeBytes = int64Cell(row, iSize);
        info.comment = stringCell(row, iComment);
        info.message = stringCell(row, iMessage);
        out.append(info);
    }
    return out;
}

QString buildSapHanaBackupDataSql(const QString &filePrefix,
                                  const QString &comment,
                                  bool asynchronous) {
    return buildBackupCommandSql(QStringLiteral("BACKUP DATA"), filePrefix, comment, asynchronous);
}

QString buildSapHanaBackupIncrementalSql(const QString &filePrefix,
                                         const QString &comment,
                                         bool asynchronous) {
    return buildBackupCommandSql(QStringLiteral("BACKUP DATA INCREMENTAL"), filePrefix, comment, asynchronous);
}

QString buildSapHanaSavepointSql() {
    return QStringLiteral("ALTER SYSTEM SAVEPOINT;");
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeSapHanaDbaSql(const ConnectionProfile &profile,
                                 const QString &sql,
                                 const Cancellation &cancel,
                                 QueryLimits limits) {
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

QVector<SapHanaServiceMemoryInfo> fetchSapHanaServiceMemory(const ConnectionProfile &profile,
                                                            int limit,
                                                            const Cancellation &cancel,
                                                            QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildSapHanaServiceMemorySql(limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseSapHanaServiceMemory(res);
}

QVector<SapHanaHostResourceInfo> fetchSapHanaHostResource(const ConnectionProfile &profile,
                                                           int limit,
                                                           const Cancellation &cancel,
                                                           QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildSapHanaHostResourceSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseSapHanaHostResource(res);
}

QVector<SapHanaDatabaseInfo> fetchSapHanaDatabaseOverview(const ConnectionProfile &profile,
                                                          const Cancellation &cancel,
                                                          QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildSapHanaDatabaseOverviewSql(), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseSapHanaDatabaseOverview(res);
}

QVector<SapHanaCsTableInfo> fetchSapHanaCsTables(const ConnectionProfile &profile,
                                                 const QString &schemaFilter,
                                                 const QString &tableFilter,
                                                 int limit,
                                                 const Cancellation &cancel,
                                                 QString *errorOut) {
    QString sql;
    try {
        sql = buildSapHanaCsTablesSql(schemaFilter, tableFilter, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseSapHanaCsTables(res);
}

QVector<SapHanaDeltaMergeStatInfo> fetchSapHanaDeltaMergeStats(const ConnectionProfile &profile,
                                                               const QString &schemaFilter,
                                                               const QString &tableFilter,
                                                               bool onlyFailures,
                                                               int limit,
                                                               const Cancellation &cancel,
                                                               QString *errorOut) {
    QString sql;
    try {
        sql = buildSapHanaDeltaMergeStatsSql(schemaFilter, tableFilter, onlyFailures, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseSapHanaDeltaMergeStats(res);
}

QVector<SapHanaBlockedTxInfo> fetchSapHanaBlockedTransactions(const ConnectionProfile &profile,
                                                              int limit,
                                                              const Cancellation &cancel,
                                                              QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildSapHanaBlockedTransactionsSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseSapHanaBlockedTransactions(res);
}

QVector<SapHanaExpensiveSqlInfo> fetchSapHanaExpensiveStatements(const ConnectionProfile &profile,
                                                                 const QString &schemaFilter,
                                                                 double minDurationMs,
                                                                 int limit,
                                                                 const Cancellation &cancel,
                                                                 QString *errorOut) {
    QString sql;
    try {
        sql = buildSapHanaExpensiveStatementsSql(schemaFilter, minDurationMs, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseSapHanaExpensiveStatements(res);
}

QVector<SapHanaBackupCatalogInfo> fetchSapHanaBackupCatalog(const ConnectionProfile &profile,
                                                            const QString &entryTypeFilter,
                                                            int limit,
                                                            const Cancellation &cancel,
                                                            QString *errorOut) {
    QString sql;
    try {
        sql = buildSapHanaBackupCatalogSql(entryTypeFilter, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseSapHanaBackupCatalog(res);
}

} // namespace quesail
