// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cloud_dw_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultCloudDwMaxRows = 200;
constexpr qint64 kDefaultCloudDwMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultCloudDwMaxCellBytes = 32768;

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

void ensureSingleLineValid(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

QString quoteSqlString(const QString &value, const QString &label, bool allowNewlines = false) {
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    validateCloudDwDbaNoCredentials(value, label);
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

int clampInt(int value, int minVal, int maxVal) {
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
    return s == QLatin1String("true") || s == QLatin1String("t") ||
           s == QLatin1String("yes") || s == QLatin1String("1") ||
           s == QLatin1String("on");
}

qint64 parsePositivePid(const QString &pidText, const QString &label) {
    const QString trimmed = pidText.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    bool ok = false;
    const qint64 pid = trimmed.toLongLong(&ok);
    if (!ok || pid <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("%1必须为有效的正整数")).arg(label).toStdString());
    }
    return pid;
}

QueryResult runBoundedCloudDwQuery(const ConnectionProfile &profile,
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
            err.error = trText(QStringLiteral("无法创建云数仓数据库会话"));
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
        err.error = trText(QStringLiteral("执行云数仓 DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

QString normalizeExportFormat(const QString &format) {
    const QString upper = format.trimmed().toUpper();
    if (upper.isEmpty())
        return QStringLiteral("PARQUET");
    static const QStringList kAllowedFormats = QStringList{
        QStringLiteral("PARQUET"),
        QStringLiteral("CSV"),
        QStringLiteral("JSON"),
        QStringLiteral("AVRO"),
        QStringLiteral("ORC")
    };
    if (!kAllowedFormats.contains(upper)) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的导出格式：%1")).arg(format.trimmed()).toStdString());
    }
    return upper;
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Detection, Identifier Quoting & Safety Validation
// ---------------------------------------------------------------------------

CloudDwDbaEngine detectCloudDwDbaEngine(DatabaseKind kind) {
    if (kind == DatabaseKind::Redshift)
        return CloudDwDbaEngine::Redshift;
    if (kind == DatabaseKind::Hologres)
        return CloudDwDbaEngine::Hologres;
    return CloudDwDbaEngine::BigQuery;
}

QString cloudDwDbaEngineDisplayName(CloudDwDbaEngine engine) {
    switch (engine) {
    case CloudDwDbaEngine::BigQuery:
        return QStringLiteral("BigQuery");
    case CloudDwDbaEngine::Redshift:
        return QStringLiteral("Redshift");
    case CloudDwDbaEngine::Hologres:
        return QStringLiteral("Hologres");
    }
    return QStringLiteral("BigQuery");
}

QString cloudDwDbaEngineShortKey(CloudDwDbaEngine engine) {
    switch (engine) {
    case CloudDwDbaEngine::BigQuery:
        return QStringLiteral("bigquery");
    case CloudDwDbaEngine::Redshift:
        return QStringLiteral("redshift");
    case CloudDwDbaEngine::Hologres:
        return QStringLiteral("hologres");
    }
    return QStringLiteral("bigquery");
}

QString validateCloudDwDbaRegion(const QString &region) {
    QString trimmed = region.trimmed().toLower();
    if (trimmed.isEmpty())
        return QStringLiteral("region-us");
    if (!trimmed.startsWith(QLatin1String("region-")))
        trimmed = QStringLiteral("region-") + trimmed;
    static const QRegularExpression re(QStringLiteral(R"re(^region-[a-z0-9][a-z0-9-]{0,62}$)re"));
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("无效的 BigQuery 区域标识：%1")).arg(region.trimmed()).toStdString());
    }
    return trimmed;
}

void validateCloudDwDbaNoCredentials(const QString &input, const QString &label) {
    const QString fieldName = label.trimmed().isEmpty()
                                  ? trText(QStringLiteral("输入参数"))
                                  : label.trimmed();
    // Catch AWS access keys, GCP API keys, PEM blocks, bearer tokens, and _-joined credential keywords.
    static const QRegularExpression credKeywordRe(
        QStringLiteral(R"re((?:^|[^A-Za-z0-9])(?:password|passwd|pwd|secret|accesskey|access_key|access_key_id|secret_access_key|aws_access_key_id|aws_secret_access_key|session_token|security_token|private_key|api_key|apikey|access_token|refresh_token|bearer|authorization|credentials|client_secret|service_account_key)(?:$|[^A-Za-z0-9]))re"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression awsKeyRe(
        QStringLiteral(R"re((?:^|[^A-Za-z0-9])(?:AKIA|ASIA|ABIA|ACCA)[0-9A-Z]{16}(?:$|[^A-Za-z0-9]))re"));
    static const QRegularExpression gcpKeyRe(
        QStringLiteral(R"re(AIza[0-9A-Za-z\-_]{20,})re"));
    static const QRegularExpression pemRe(
        QStringLiteral(R"re(-----BEGIN\s+[A-Z0-9\s]*PRIVATE\s+KEY-----)re"),
        QRegularExpression::CaseInsensitiveOption);

    if (credKeywordRe.match(input).hasMatch() ||
        awsKeyRe.match(input).hasMatch() ||
        gcpKeyRe.match(input).hasMatch() ||
        pemRe.match(input).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1检测到疑似凭证或密钥内容，已拒绝生成明文 SQL"))
                .arg(fieldName)
                .toStdString());
    }
}

QString quoteCloudDwDbaIdentifier(CloudDwDbaEngine engine,
                                  const QString &identifier,
                                  const QString &label) {
    const QString fieldName = label.trimmed().isEmpty()
                                  ? trText(QStringLiteral("标识符"))
                                  : label.trimmed();
    const QString trimmed = identifier.trimmed();
    ensureSingleLineValid(trimmed, fieldName, true);
    if (int(trimmed.size()) > 256) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超出上限（256 字符）")).arg(fieldName).toStdString());
    }
    if (engine == CloudDwDbaEngine::BigQuery) {
        QString escaped = trimmed;
        escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        escaped.replace(QLatin1Char('`'), QStringLiteral("\\`"));
        return QLatin1Char('`') + escaped + QLatin1Char('`');
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString quoteCloudDwDbaQualifiedTable(CloudDwDbaEngine engine,
                                      const QString &schema,
                                      const QString &table) {
    const QString quotedTable = quoteCloudDwDbaIdentifier(
        engine, table, trText(QStringLiteral("表名")));
    if (schema.trimmed().isEmpty())
        return quotedTable;
    const QString quotedSchema = quoteCloudDwDbaIdentifier(
        engine, schema,
        engine == CloudDwDbaEngine::BigQuery
            ? trText(QStringLiteral("数据集名"))
            : trText(QStringLiteral("Schema 名")));
    return quotedSchema + QLatin1Char('.') + quotedTable;
}

// ---------------------------------------------------------------------------
// 1. Jobs, Slot & Scan Cost
// ---------------------------------------------------------------------------

QString buildCloudDwDbaJobCostSql(CloudDwDbaEngine engine,
                                  const QString &region,
                                  int lookbackHours,
                                  double minDurationSec,
                                  int limit) {
    if (!std::isfinite(minDurationSec) || minDurationSec < 0.0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小执行耗时不能为负数或非有限数值")).toStdString());
    }
    const int safeHours = clampInt(lookbackHours, 1, 720);
    const int safeLimit = clampInt(limit, 1, 500);
    const qint64 minMs = static_cast<qint64>(std::llround(minDurationSec * 1000.0));

    if (engine == CloudDwDbaEngine::BigQuery) {
        const QString safeRegion = validateCloudDwDbaRegion(region);
        QString sql = QStringLiteral(
            "SELECT job_id, user_email, state, job_type, creation_time, end_time, "
            "TIMESTAMP_DIFF(end_time, start_time, MILLISECOND) AS duration_ms, "
            "total_bytes_processed, total_bytes_billed, total_slot_ms, cache_hit, query "
            "FROM `%1`.INFORMATION_SCHEMA.JOBS_BY_PROJECT "
            "WHERE creation_time >= TIMESTAMP_SUB(CURRENT_TIMESTAMP(), INTERVAL %2 HOUR)")
                          .arg(safeRegion)
                          .arg(safeHours);
        if (minMs > 0) {
            sql += QStringLiteral(
                " AND TIMESTAMP_DIFF(end_time, start_time, MILLISECOND) >= %1")
                       .arg(minMs);
        }
        sql += QStringLiteral(" ORDER BY total_bytes_billed DESC LIMIT %1;").arg(safeLimit);
        return sql;
    }

    if (engine == CloudDwDbaEngine::Redshift) {
        QString sql = QStringLiteral(
            "SELECT query AS query_id, userid, \"database\", starttime, endtime, "
            "elapsed / 1000.0 AS duration_ms, aborted, substring AS query "
            "FROM SVL_QLOG "
            "WHERE starttime >= DATEADD(hour, -%1, GETDATE())")
                          .arg(safeHours);
        if (minMs > 0) {
            sql += QStringLiteral(" AND elapsed >= %1").arg(minMs * 1000LL);
        }
        sql += QStringLiteral(" ORDER BY elapsed DESC LIMIT %1;").arg(safeLimit);
        return sql;
    }

    // Hologres
    QString sql = QStringLiteral(
        "SELECT query_id, usename, status, query_start, query_end, "
        "duration AS duration_ms, read_bytes, cpu_time_ms, memory_bytes, query "
        "FROM hologres.hg_query_log "
        "WHERE query_start >= NOW() - INTERVAL '%1 hours'")
                      .arg(safeHours);
    if (minMs > 0) {
        sql += QStringLiteral(" AND duration >= %1").arg(minMs);
    }
    sql += QStringLiteral(" ORDER BY duration DESC LIMIT %1;").arg(safeLimit);
    return sql;
}

QVector<CloudDwDbaJobCostInfo> parseCloudDwDbaJobCost(CloudDwDbaEngine engine,
                                                      const QueryResult &result) {
    Q_UNUSED(engine);
    const int idIdx = findColumnIndex(result, QStringList{QStringLiteral("job_id"), QStringLiteral("query_id"), QStringLiteral("query")});
    const int userIdx = findColumnIndex(result, QStringList{QStringLiteral("user_email"), QStringLiteral("usename"), QStringLiteral("userid"), QStringLiteral("user_name"), QStringLiteral("user")});
    const int stateIdx = findColumnIndex(result, QStringList{QStringLiteral("state"), QStringLiteral("status")});
    const int typeIdx = findColumnIndex(result, QStringList{QStringLiteral("job_type"), QStringLiteral("database"), QStringLiteral("engine_type")});
    const int startIdx = findColumnIndex(result, QStringList{QStringLiteral("creation_time"), QStringLiteral("starttime"), QStringLiteral("query_start"), QStringLiteral("start_time")});
    const int endIdx = findColumnIndex(result, QStringList{QStringLiteral("end_time"), QStringLiteral("endtime"), QStringLiteral("query_end")});
    const int durIdx = findColumnIndex(result, QStringList{QStringLiteral("duration_ms"), QStringLiteral("duration"), QStringLiteral("elapsed")});
    const int procBytesIdx = findColumnIndex(result, QStringList{QStringLiteral("total_bytes_processed"), QStringLiteral("read_bytes")});
    const int billedBytesIdx = findColumnIndex(result, QStringList{QStringLiteral("total_bytes_billed")});
    const int slotIdx = findColumnIndex(result, QStringList{QStringLiteral("total_slot_ms"), QStringLiteral("cpu_time_ms")});
    const int memIdx = findColumnIndex(result, QStringList{QStringLiteral("memory_bytes")});
    const int flagIdx = findColumnIndex(result, QStringList{QStringLiteral("cache_hit"), QStringLiteral("aborted")});
    const int queryIdx = findColumnIndex(result, QStringList{QStringLiteral("query"), QStringLiteral("substring")});

    QVector<CloudDwDbaJobCostInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        CloudDwDbaJobCostInfo info;
        info.jobOrQueryId = stringCell(row, idIdx);
        info.user = stringCell(row, userIdx);
        info.state = stringCell(row, stateIdx);
        info.jobType = stringCell(row, typeIdx);
        info.startTime = stringCell(row, startIdx);
        info.endTime = stringCell(row, endIdx);
        info.durationMs = doubleCell(row, durIdx);
        info.totalBytesProcessed = int64Cell(row, procBytesIdx);
        info.totalBytesBilled = int64Cell(row, billedBytesIdx);
        info.slotMsOrCpuMs = int64Cell(row, slotIdx);
        info.memoryBytes = int64Cell(row, memIdx);
        info.cacheHitOrAborted = boolCell(row, flagIdx);
        info.query = stringCell(row, queryIdx);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Storage, Shards & Table Bloat
// ---------------------------------------------------------------------------

QString buildCloudDwDbaTableStorageSql(CloudDwDbaEngine engine,
                                       const QString &schemaFilter,
                                       const QString &tableFilter,
                                       const QString &region,
                                       int limit) {
    const int safeLimit = clampInt(limit, 1, 500);
    const QString schemaTrim = schemaFilter.trimmed();
    const QString tableTrim = tableFilter.trimmed();
    ensureSingleLineValid(schemaTrim, trText(QStringLiteral("Schema 过滤")), false);
    ensureSingleLineValid(tableTrim, trText(QStringLiteral("表名过滤")), false);

    QStringList clauses;
    if (engine == CloudDwDbaEngine::BigQuery) {
        const QString safeRegion = validateCloudDwDbaRegion(region);
        if (!schemaTrim.isEmpty())
            clauses.append(QStringLiteral("table_schema = %1")
                               .arg(quoteSqlString(schemaTrim, trText(QStringLiteral("数据集名")))));
        if (!tableTrim.isEmpty())
            clauses.append(QStringLiteral("table_name = %1")
                               .arg(quoteSqlString(tableTrim, trText(QStringLiteral("表名")))));
        QString sql = QStringLiteral(
            "SELECT table_schema, table_name, total_rows, total_logical_bytes, "
            "active_logical_bytes, long_term_logical_bytes, total_physical_bytes, "
            "time_travel_physical_bytes, fail_safe_physical_bytes "
            "FROM `%1`.INFORMATION_SCHEMA.TABLE_STORAGE")
                          .arg(safeRegion);
        if (!clauses.isEmpty())
            sql += QStringLiteral(" WHERE ") + clauses.join(QStringLiteral(" AND "));
        sql += QStringLiteral(" ORDER BY total_logical_bytes DESC LIMIT %1;").arg(safeLimit);
        return sql;
    }

    if (engine == CloudDwDbaEngine::Redshift) {
        if (!schemaTrim.isEmpty())
            clauses.append(QStringLiteral("\"schema\" = %1")
                               .arg(quoteSqlString(schemaTrim, trText(QStringLiteral("Schema 名")))));
        if (!tableTrim.isEmpty())
            clauses.append(QStringLiteral("\"table\" = %1")
                               .arg(quoteSqlString(tableTrim, trText(QStringLiteral("表名")))));
        QString sql = QStringLiteral(
            "SELECT \"schema\", \"table\", diststyle, sortkey1, size AS size_mb, "
            "tbl_rows, unsorted, stats_off, skew_rows, vacuum_sort_benefit "
            "FROM SVV_TABLE_INFO");
        if (!clauses.isEmpty())
            sql += QStringLiteral(" WHERE ") + clauses.join(QStringLiteral(" AND "));
        sql += QStringLiteral(" ORDER BY size DESC LIMIT %1;").arg(safeLimit);
        return sql;
    }

    // Hologres
    if (!schemaTrim.isEmpty())
        clauses.append(QStringLiteral("schema_name = %1")
                           .arg(quoteSqlString(schemaTrim, trText(QStringLiteral("Schema 名")))));
    if (!tableTrim.isEmpty())
        clauses.append(QStringLiteral("table_name = %1")
                           .arg(quoteSqlString(tableTrim, trText(QStringLiteral("表名")))));
    QString sql = QStringLiteral(
        "SELECT schema_name, table_name, total_size, hot_size, cold_size, "
        "shard_count, row_count, orientation "
        "FROM hologres.hg_table_storage_status");
    if (!clauses.isEmpty())
        sql += QStringLiteral(" WHERE ") + clauses.join(QStringLiteral(" AND "));
    sql += QStringLiteral(" ORDER BY total_size DESC LIMIT %1;").arg(safeLimit);
    return sql;
}

QVector<CloudDwDbaTableStorageInfo> parseCloudDwDbaTableStorage(CloudDwDbaEngine engine,
                                                                const QueryResult &result) {
    const int schemaIdx = findColumnIndex(result, QStringList{QStringLiteral("table_schema"), QStringLiteral("schema"), QStringLiteral("schema_name")});
    const int tableIdx = findColumnIndex(result, QStringList{QStringLiteral("table_name"), QStringLiteral("table")});
    const int rowsIdx = findColumnIndex(result, QStringList{QStringLiteral("total_rows"), QStringLiteral("tbl_rows"), QStringLiteral("row_count")});
    const int totalIdx = findColumnIndex(result, QStringList{QStringLiteral("total_logical_bytes"), QStringLiteral("total_size"), QStringLiteral("size_mb"), QStringLiteral("size")});
    const int activeIdx = findColumnIndex(result, QStringList{QStringLiteral("active_logical_bytes"), QStringLiteral("hot_size"), QStringLiteral("total_physical_bytes")});
    const int coldIdx = findColumnIndex(result, QStringList{QStringLiteral("long_term_logical_bytes"), QStringLiteral("cold_size")});
    const int ttIdx = findColumnIndex(result, QStringList{QStringLiteral("time_travel_physical_bytes"), QStringLiteral("fail_safe_physical_bytes")});
    const int unsortedIdx = findColumnIndex(result, QStringList{QStringLiteral("unsorted")});
    const int statsIdx = findColumnIndex(result, QStringList{QStringLiteral("stats_off"), QStringLiteral("skew_rows")});
    const int shardIdx = findColumnIndex(result, QStringList{QStringLiteral("shard_count")});
    const int distIdx = findColumnIndex(result, QStringList{QStringLiteral("diststyle"), QStringLiteral("orientation")});
    const int extraIdx = findColumnIndex(result, QStringList{QStringLiteral("sortkey1"), QStringLiteral("vacuum_sort_benefit"), QStringLiteral("fail_safe_physical_bytes")});

    QVector<CloudDwDbaTableStorageInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        CloudDwDbaTableStorageInfo info;
        info.schemaName = stringCell(row, schemaIdx);
        info.tableName = stringCell(row, tableIdx);
        info.rowCount = int64Cell(row, rowsIdx);
        info.totalBytes = int64Cell(row, totalIdx);
        if (engine == CloudDwDbaEngine::Redshift && totalIdx >= 0) {
            const QString colName = result.columns.at(totalIdx).trimmed().toLower();
            if (colName == QLatin1String("size_mb") || colName == QLatin1String("size")) {
                info.timeTravelOrUnsortedMetric = info.totalBytes;
                info.totalBytes = info.totalBytes * 1024LL * 1024LL;
            }
        } else {
            info.timeTravelOrUnsortedMetric = int64Cell(row, ttIdx);
        }
        info.activeOrHotBytes = int64Cell(row, activeIdx);
        info.longTermOrColdBytes = int64Cell(row, coldIdx);
        info.bloatOrUnsortedPct = doubleCell(row, unsortedIdx);
        info.statsOffOrSkew = doubleCell(row, statsIdx);
        info.shardCount = int64Cell(row, shardIdx);
        info.distOrOrientation = stringCell(row, distIdx);
        info.extraDetail = stringCell(row, extraIdx);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. Locks, Waits & Active Sessions
// ---------------------------------------------------------------------------

QString buildCloudDwDbaLocksAndSessionsSql(CloudDwDbaEngine engine,
                                           const QString &region,
                                           int limit) {
    const int safeLimit = clampInt(limit, 1, 500);
    if (engine == CloudDwDbaEngine::Redshift) {
        return QStringLiteral(
            "SELECT l.lock_owner_pid AS pid, s.user_name, l.txn_db, "
            "CAST(l.table_id AS VARCHAR) AS object_name, l.lock_mode, l.lock_status, "
            "s.starttime "
            "FROM STV_LOCKS l "
            "LEFT JOIN STV_SESSIONS s ON s.process = l.lock_owner_pid "
            "ORDER BY l.lock_owner_pid DESC LIMIT %1;")
            .arg(safeLimit);
    }

    if (engine == CloudDwDbaEngine::Hologres) {
        return QStringLiteral(
            "SELECT a.pid, a.usename, a.datname, "
            "COALESCE(c.relname, l.locktype) AS object_name, "
            "l.mode AS lock_mode, l.granted, a.state, a.wait_event, "
            "a.query_start, a.query "
            "FROM pg_locks l "
            "JOIN pg_stat_activity a ON a.pid = l.pid "
            "LEFT JOIN pg_class c ON c.oid = l.relation "
            "WHERE a.pid <> pg_backend_pid() "
            "ORDER BY l.granted ASC, a.query_start ASC LIMIT %1;")
            .arg(safeLimit);
    }

    // BigQuery active running jobs preview
    const QString safeRegion = validateCloudDwDbaRegion(region);
    return QStringLiteral(
        "SELECT job_id, user_email, state, job_type, creation_time, "
        "start_time, total_slot_ms, query "
        "FROM `%1`.INFORMATION_SCHEMA.JOBS_BY_PROJECT "
        "WHERE state IN ('PENDING', 'RUNNING') "
        "AND creation_time >= TIMESTAMP_SUB(CURRENT_TIMESTAMP(), INTERVAL 24 HOUR) "
        "ORDER BY creation_time DESC LIMIT %2;")
        .arg(safeRegion)
        .arg(safeLimit);
}

QVector<CloudDwDbaLockSessionInfo> parseCloudDwDbaLocksAndSessions(CloudDwDbaEngine engine,
                                                                   const QueryResult &result) {
    Q_UNUSED(engine);
    const int pidIdx = findColumnIndex(result, QStringList{QStringLiteral("pid"), QStringLiteral("lock_owner_pid"), QStringLiteral("job_id")});
    const int userIdx = findColumnIndex(result, QStringList{QStringLiteral("usename"), QStringLiteral("user_name"), QStringLiteral("user_email"), QStringLiteral("txn_owner")});
    const int dbIdx = findColumnIndex(result, QStringList{QStringLiteral("datname"), QStringLiteral("txn_db"), QStringLiteral("database"), QStringLiteral("job_type")});
    const int objIdx = findColumnIndex(result, QStringList{QStringLiteral("object_name"), QStringLiteral("relname"), QStringLiteral("table_id")});
    const int modeIdx = findColumnIndex(result, QStringList{QStringLiteral("lock_mode"), QStringLiteral("mode"), QStringLiteral("locktype")});
    const int stateIdx = findColumnIndex(result, QStringList{QStringLiteral("lock_status"), QStringLiteral("state"), QStringLiteral("status")});
    const int grantedIdx = findColumnIndex(result, QStringList{QStringLiteral("granted")});
    const int waitIdx = findColumnIndex(result, QStringList{QStringLiteral("wait_event"), QStringLiteral("total_slot_ms")});
    const int startIdx = findColumnIndex(result, QStringList{QStringLiteral("query_start"), QStringLiteral("starttime"), QStringLiteral("start_time"), QStringLiteral("creation_time")});
    const int queryIdx = findColumnIndex(result, QStringList{QStringLiteral("query")});

    QVector<CloudDwDbaLockSessionInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        CloudDwDbaLockSessionInfo info;
        info.pidOrJobId = stringCell(row, pidIdx);
        info.user = stringCell(row, userIdx);
        info.database = stringCell(row, dbIdx);
        info.objectName = stringCell(row, objIdx);
        info.lockModeOrType = stringCell(row, modeIdx);
        info.statusOrState = stringCell(row, stateIdx);
        info.granted = (grantedIdx >= 0) ? boolCell(row, grantedIdx)
                                         : (info.statusOrState.compare(QLatin1String("Waiting"), Qt::CaseInsensitive) != 0);
        info.waitDetail = stringCell(row, waitIdx);
        info.startedAt = stringCell(row, startIdx);
        info.query = stringCell(row, queryIdx);
        out.append(info);
    }
    return out;
}

QString buildCloudDwDbaCancelSessionSql(CloudDwDbaEngine engine,
                                        const QString &pidOrJobId) {
    if (engine == CloudDwDbaEngine::Redshift) {
        const qint64 pid = parsePositivePid(pidOrJobId, trText(QStringLiteral("会话 PID")));
        return QStringLiteral("CANCEL %1;").arg(pid);
    }
    if (engine == CloudDwDbaEngine::Hologres) {
        const qint64 pid = parsePositivePid(pidOrJobId, trText(QStringLiteral("会话 PID")));
        return QStringLiteral("SELECT pg_terminate_backend(%1);").arg(pid);
    }
    const QString trimmed = pidOrJobId.trimmed();
    ensureSingleLineValid(trimmed, trText(QStringLiteral("作业 ID")), true);
    validateCloudDwDbaNoCredentials(trimmed, trText(QStringLiteral("作业 ID")));
    static const QRegularExpression jobIdRe(QStringLiteral(R"re(^[A-Za-z0-9_.:<>-]{1,128}$)re"));
    if (!jobIdRe.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("无效的 BigQuery 作业 ID：%1")).arg(trimmed).toStdString());
    }
    return trText(QStringLiteral("-- BigQuery 需通过 CLI 或 Jobs API 取消作业\nbq cancel %1"))
        .arg(trimmed);
}

// ---------------------------------------------------------------------------
// 4. Maintenance, Materialized Views & Redacted Export Wizards
// ---------------------------------------------------------------------------

QString buildCloudDwDbaVacuumSql(CloudDwDbaEngine engine,
                                 const QString &schema,
                                 const QString &table,
                                 const QString &mode) {
    const QString qualified = quoteCloudDwDbaQualifiedTable(engine, schema, table);
    const QString modeUpper = mode.trimmed().toUpper();
    if (engine == CloudDwDbaEngine::BigQuery) {
        return trText(QStringLiteral("-- BigQuery 为全托管无服务器架构，无需手动执行 VACUUM：%1"))
            .arg(qualified);
    }
    if (engine == CloudDwDbaEngine::Redshift) {
        if (modeUpper.isEmpty())
            return QStringLiteral("VACUUM %1;").arg(qualified);
        static const QStringList kRsModes = QStringList{
            QStringLiteral("FULL"),
            QStringLiteral("SORT ONLY"),
            QStringLiteral("DELETE ONLY"),
            QStringLiteral("REINDEX"),
            QStringLiteral("BOOST")
        };
        if (!kRsModes.contains(modeUpper)) {
            throw std::runtime_error(
                trText(QStringLiteral("不支持的 Redshift VACUUM 模式：%1")).arg(mode.trimmed()).toStdString());
        }
        return QStringLiteral("VACUUM %1 %2;").arg(modeUpper, qualified);
    }
    // Hologres
    if (modeUpper.isEmpty())
        return QStringLiteral("VACUUM %1;").arg(qualified);
    static const QStringList kHgModes = QStringList{
        QStringLiteral("FULL"),
        QStringLiteral("ANALYZE")
    };
    if (!kHgModes.contains(modeUpper)) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 Hologres VACUUM 模式：%1")).arg(mode.trimmed()).toStdString());
    }
    return QStringLiteral("VACUUM %1 %2;").arg(modeUpper, qualified);
}

QString buildCloudDwDbaAnalyzeSql(CloudDwDbaEngine engine,
                                  const QString &schema,
                                  const QString &table) {
    const QString qualified = quoteCloudDwDbaQualifiedTable(engine, schema, table);
    if (engine == CloudDwDbaEngine::BigQuery) {
        return trText(QStringLiteral("-- BigQuery 自动维护列统计信息，无需手动执行 ANALYZE：%1"))
            .arg(qualified);
    }
    return QStringLiteral("ANALYZE %1;").arg(qualified);
}

QString buildCloudDwDbaExportSql(CloudDwDbaEngine engine,
                                 const QString &schema,
                                 const QString &table,
                                 const QString &targetUri,
                                 const QString &format,
                                 const QString &iamRolePlaceholder) {
    const QString qualified = quoteCloudDwDbaQualifiedTable(engine, schema, table);
    const QString safeFormat = normalizeExportFormat(format);
    const QString uriTrim = targetUri.trimmed();
    ensureSingleLineValid(uriTrim, trText(QStringLiteral("导出路径 URI")), true);
    validateCloudDwDbaNoCredentials(uriTrim, trText(QStringLiteral("导出路径 URI")));

    if (engine == CloudDwDbaEngine::BigQuery) {
        if (!uriTrim.startsWith(QLatin1String("gs://"), Qt::CaseInsensitive) &&
            uriTrim != QLatin1String("<GCS_URI>")) {
            throw std::runtime_error(
                trText(QStringLiteral("BigQuery EXPORT DATA 目标 URI 必须以 gs:// 开头或使用 <GCS_URI>"))
                    .toStdString());
        }
        return QStringLiteral(
            "EXPORT DATA OPTIONS (\n"
            "  uri = %1,\n"
            "  format = '%2',\n"
            "  overwrite = true\n"
            ") AS\n"
            "SELECT * FROM %3;")
            .arg(quoteSqlString(uriTrim, trText(QStringLiteral("导出路径 URI"))),
                 safeFormat,
                 qualified);
    }

    if (engine == CloudDwDbaEngine::Redshift) {
        if (!uriTrim.startsWith(QLatin1String("s3://"), Qt::CaseInsensitive) &&
            uriTrim != QLatin1String("<S3_URI>")) {
            throw std::runtime_error(
                trText(QStringLiteral("Redshift UNLOAD 目标 URI 必须以 s3:// 开头或使用 <S3_URI>"))
                    .toStdString());
        }
        const QString roleTrim = iamRolePlaceholder.trimmed();
        if (!roleTrim.isEmpty())
            validateCloudDwDbaNoCredentials(roleTrim, trText(QStringLiteral("IAM Role")));
        // Always redact IAM role into placeholder so no account ID / secret ARN leaks into generated SQL.
        const QString redactedRole = QStringLiteral("<IAM_ROLE>");
        const QString unloadQuery = QStringLiteral("SELECT * FROM %1").arg(qualified);
        return QStringLiteral(
            "UNLOAD (%1)\n"
            "TO %2\n"
            "IAM_ROLE '%3'\n"
            "FORMAT AS %4\n"
            "PARALLEL ON;")
            .arg(quoteSqlString(unloadQuery, trText(QStringLiteral("导出查询"))),
                 quoteSqlString(uriTrim, trText(QStringLiteral("导出路径 URI"))),
                 redactedRole,
                 safeFormat);
    }

    // Hologres redacted export template
    return trText(QStringLiteral("-- Hologres 导出前请替换路径占位符，切勿在 SQL 中写入密钥\nCOPY %1 TO %2 WITH (FORMAT %3);"))
        .arg(qualified,
             quoteSqlString(uriTrim, trText(QStringLiteral("导出路径 URI"))),
             safeFormat);
}

QString buildCloudDwDbaMaterializedViewSql(CloudDwDbaEngine engine,
                                           const QString &schema,
                                           const QString &viewName) {
    const QString qualified = quoteCloudDwDbaQualifiedTable(engine, schema, viewName);
    if (engine == CloudDwDbaEngine::BigQuery) {
        return QStringLiteral("CALL BQ.REFRESH_MATERIALIZED_VIEW(%1);")
            .arg(quoteSqlString(qualified, trText(QStringLiteral("物化视图名称"))));
    }
    return QStringLiteral("REFRESH MATERIALIZED VIEW %1;").arg(qualified);
}

QString buildCloudDwDbaHologresTableGroupSql(const QString &action,
                                             const QString &tableGroupName,
                                             int shardCount,
                                             const QString &schema,
                                             const QString &table) {
    const QString act = action.trimmed().toLower();
    const QString tgTrim = tableGroupName.trimmed();
    ensureSingleLineValid(tgTrim, trText(QStringLiteral("Table Group 名称")), act != QLatin1String("inspect"));
    validateCloudDwDbaNoCredentials(tgTrim, trText(QStringLiteral("Table Group 名称")));

    if (act == QLatin1String("inspect")) {
        if (tgTrim.isEmpty()) {
            return QStringLiteral(
                "SELECT hg_table_group_name, shard_count, property_key, property_value "
                "FROM hologres.hg_table_group_properties "
                "ORDER BY hg_table_group_name LIMIT 100;");
        }
        return QStringLiteral(
            "SELECT hg_table_group_name, shard_count, property_key, property_value "
            "FROM hologres.hg_table_group_properties "
            "WHERE hg_table_group_name = %1 LIMIT 100;")
            .arg(quoteSqlString(tgTrim, trText(QStringLiteral("Table Group 名称"))));
    }

    if (act == QLatin1String("create")) {
        if (shardCount < 1 || shardCount > 1024) {
            throw std::runtime_error(
                trText(QStringLiteral("Shard 数量必须在 1 到 1024 之间")).toStdString());
        }
        return QStringLiteral("CALL hg_create_table_group(%1, %2);")
            .arg(quoteSqlString(tgTrim, trText(QStringLiteral("Table Group 名称"))))
            .arg(shardCount);
    }

    if (act == QLatin1String("move")) {
        const QString qualified = quoteCloudDwDbaQualifiedTable(
            CloudDwDbaEngine::Hologres, schema, table);
        return QStringLiteral("CALL hg_move_table_to_table_group(%1, %2);")
            .arg(quoteSqlString(qualified, trText(QStringLiteral("目标表"))),
                 quoteSqlString(tgTrim, trText(QStringLiteral("Table Group 名称"))));
    }

    if (act == QLatin1String("reshard")) {
        if (shardCount < 1 || shardCount > 1024) {
            throw std::runtime_error(
                trText(QStringLiteral("Shard 数量必须在 1 到 1024 之间")).toStdString());
        }
        return QStringLiteral("CALL hg_set_table_group_property(%1, 'shard_count', '%2');")
            .arg(quoteSqlString(tgTrim, trText(QStringLiteral("Table Group 名称"))))
            .arg(shardCount);
    }

    throw std::runtime_error(
        trText(QStringLiteral("不支持的 Table Group 操作：%1")).arg(action.trimmed()).toStdString());
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeCloudDwDbaSql(const ConnectionProfile &profile,
                                 const QString &sql,
                                 const Cancellation &cancel,
                                 QueryLimits limits) {
    return runBoundedCloudDwQuery(profile, sql, cancel, limits, nullptr);
}

QVector<CloudDwDbaJobCostInfo> fetchCloudDwDbaJobCost(const ConnectionProfile &profile,
                                                      const QString &region,
                                                      int lookbackHours,
                                                      double minDurationSec,
                                                      int limit,
                                                      const Cancellation &cancel,
                                                      QString *errorOut) {
    const CloudDwDbaEngine engine = detectCloudDwDbaEngine(profile.driver);
    const QString sql = buildCloudDwDbaJobCostSql(engine, region, lookbackHours, minDurationSec, limit);
    const QueryLimits limits{clampInt(limit, 1, 500), kDefaultCloudDwMaxBytes, kDefaultCloudDwMaxCellBytes};
    const QueryResult res = runBoundedCloudDwQuery(profile, sql, cancel, limits, errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseCloudDwDbaJobCost(engine, res);
}

QVector<CloudDwDbaTableStorageInfo> fetchCloudDwDbaTableStorage(const ConnectionProfile &profile,
                                                                const QString &schemaFilter,
                                                                const QString &tableFilter,
                                                                const QString &region,
                                                                int limit,
                                                                const Cancellation &cancel,
                                                                QString *errorOut) {
    const CloudDwDbaEngine engine = detectCloudDwDbaEngine(profile.driver);
    const QString sql = buildCloudDwDbaTableStorageSql(engine, schemaFilter, tableFilter, region, limit);
    const QueryLimits limits{clampInt(limit, 1, 500), kDefaultCloudDwMaxBytes, kDefaultCloudDwMaxCellBytes};
    const QueryResult res = runBoundedCloudDwQuery(profile, sql, cancel, limits, errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseCloudDwDbaTableStorage(engine, res);
}

QVector<CloudDwDbaLockSessionInfo> fetchCloudDwDbaLocksAndSessions(const ConnectionProfile &profile,
                                                                   const QString &region,
                                                                   int limit,
                                                                   const Cancellation &cancel,
                                                                   QString *errorOut) {
    const CloudDwDbaEngine engine = detectCloudDwDbaEngine(profile.driver);
    const QString sql = buildCloudDwDbaLocksAndSessionsSql(engine, region, limit);
    const QueryLimits limits{clampInt(limit, 1, 500), kDefaultCloudDwMaxBytes, kDefaultCloudDwMaxCellBytes};
    const QueryResult res = runBoundedCloudDwQuery(profile, sql, cancel, limits, errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseCloudDwDbaLocksAndSessions(engine, res);
}

} // namespace quesail
