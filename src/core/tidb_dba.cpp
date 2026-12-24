// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tidb_dba.hpp"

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
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

bool hasUnquotedSemicolon(const QString &sql) {
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inLineComment = false;
    bool inBlockComment = false;

    const int len = int(sql.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < len) ? sql.at(i + 1) : QChar();

        if (inLineComment) {
            if (ch == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (inSingle) {
            if (ch == QLatin1Char('\\') && i + 1 < len) {
                ++i;
            } else if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            if (ch == QLatin1Char('\\') && i + 1 < len) {
                ++i;
            } else if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"'))
                    ++i;
                else
                    inDouble = false;
            }
            continue;
        }
        if (inBacktick) {
            if (ch == QLatin1Char('`')) {
                if (next == QLatin1Char('`'))
                    ++i;
                else
                    inBacktick = false;
            }
            continue;
        }

        if (ch == QLatin1Char('#')) {
            inLineComment = true;
        } else if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            ++i;
        } else if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
        } else if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('"')) {
            inDouble = true;
        } else if (ch == QLatin1Char('`')) {
            inBacktick = true;
        } else if (ch == QLatin1Char(';')) {
            return true;
        }
    }
    return false;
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
    return static_cast<qint64>(v.toDouble());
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

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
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
            err.error = trText(QStringLiteral("无法创建 TiDB 数据库会话"));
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
        err.error = trText(QStringLiteral("执行 TiDB DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Identifier Validation & Quoting
// ---------------------------------------------------------------------------

QString quoteTidbIdentifier(const QString &identifier, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    ensureValidSingleLine(identifier, fieldLabel, true);
    QString trimmed = identifier.trimmed();
    if (int(trimmed.size()) > 128) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过 128 个字符限制")).arg(fieldLabel).toStdString());
    }
    trimmed.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QLatin1Char('`') + trimmed + QLatin1Char('`');
}

// ---------------------------------------------------------------------------
// 1. Cluster Topology & Nodes
// ---------------------------------------------------------------------------

QString buildTidbClusterInfoSql() {
    return QStringLiteral(
        "SELECT TYPE, INSTANCE, STATUS_ADDRESS, VERSION, GIT_HASH, START_TIME, UPTIME\n"
        "FROM INFORMATION_SCHEMA.CLUSTER_INFO\n"
        "ORDER BY TYPE, INSTANCE;");
}

QVector<TidbClusterNodeInfo> parseTidbClusterInfo(const QueryResult &result) {
    QVector<TidbClusterNodeInfo> out;
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iInstance = findColumnIndex(result, QStringList{QStringLiteral("instance")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status_address")});
    const int iVersion = findColumnIndex(result, QStringList{QStringLiteral("version")});
    const int iGit = findColumnIndex(result, QStringList{QStringLiteral("git_hash")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("start_time")});
    const int iUptime = findColumnIndex(result, QStringList{QStringLiteral("uptime")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TidbClusterNodeInfo info;
        info.type = stringCell(row, iType);
        info.instance = stringCell(row, iInstance);
        info.statusAddress = stringCell(row, iStatus);
        info.version = stringCell(row, iVersion);
        info.gitHash = stringCell(row, iGit);
        info.startTime = stringCell(row, iStart);
        info.uptime = stringCell(row, iUptime);
        out.append(info);
    }
    return out;
}

QString buildTidbStoreStatusSql() {
    return QStringLiteral(
        "SELECT STORE_ID, ADDRESS, STORE_STATE_NAME, CAPACITY, AVAILABLE,\n"
        "       LEADER_COUNT, LEADER_SIZE, REGION_COUNT, REGION_SIZE, LABEL\n"
        "FROM INFORMATION_SCHEMA.TIKV_STORE_STATUS\n"
        "ORDER BY STORE_ID;");
}

QVector<TidbStoreStatus> parseTidbStoreStatus(const QueryResult &result) {
    QVector<TidbStoreStatus> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("store_id")});
    const int iAddr = findColumnIndex(result, QStringList{QStringLiteral("address")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("store_state_name")});
    const int iCap = findColumnIndex(result, QStringList{QStringLiteral("capacity")});
    const int iAvail = findColumnIndex(result, QStringList{QStringLiteral("available")});
    const int iLeaderCnt = findColumnIndex(result, QStringList{QStringLiteral("leader_count")});
    const int iLeaderSize = findColumnIndex(result, QStringList{QStringLiteral("leader_size")});
    const int iRegionCnt = findColumnIndex(result, QStringList{QStringLiteral("region_count")});
    const int iRegionSize = findColumnIndex(result, QStringList{QStringLiteral("region_size")});
    const int iLabel = findColumnIndex(result, QStringList{QStringLiteral("label")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TidbStoreStatus s;
        s.storeId = int64Cell(row, iId);
        s.address = stringCell(row, iAddr);
        s.storeStateName = stringCell(row, iState);
        s.capacity = stringCell(row, iCap);
        s.available = stringCell(row, iAvail);
        s.leaderCount = int64Cell(row, iLeaderCnt);
        s.leaderSize = int64Cell(row, iLeaderSize);
        s.regionCount = int64Cell(row, iRegionCnt);
        s.regionSize = int64Cell(row, iRegionSize);
        s.label = stringCell(row, iLabel);
        out.append(s);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Region & Hotspot Analysis
// ---------------------------------------------------------------------------

QString buildTidbRegionStatusSql(const QString &dbName,
                                 const QString &tableName,
                                 int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    QStringList filters;
    const QString dbTrimmed = dbName.trimmed();
    if (!dbTrimmed.isEmpty()) {
        filters.append(QStringLiteral("DB_NAME = %1")
                           .arg(quoteStringLiteral(dbTrimmed, trText(QStringLiteral("数据库名称")))));
    }
    const QString tableTrimmed = tableName.trimmed();
    if (!tableTrimmed.isEmpty()) {
        filters.append(QStringLiteral("TABLE_NAME = %1")
                           .arg(quoteStringLiteral(tableTrimmed, trText(QStringLiteral("表名")))));
    }

    QString sql = QStringLiteral(
        "SELECT REGION_ID, DB_NAME, TABLE_NAME, INDEX_NAME,\n"
        "       APPROXIMATE_SIZE, APPROXIMATE_KEYS, WRITTEN_BYTES, READ_BYTES\n"
        "FROM INFORMATION_SCHEMA.TIKV_REGION_STATUS");
    if (!filters.isEmpty())
        sql += QStringLiteral("\nWHERE ") + filters.join(QStringLiteral(" AND "));
    sql += QStringLiteral("\nORDER BY APPROXIMATE_SIZE DESC\nLIMIT %1;").arg(boundedLimit);
    return sql;
}

QVector<TidbRegionStatus> parseTidbRegionStatus(const QueryResult &result) {
    QVector<TidbRegionStatus> out;
    const int iRegion = findColumnIndex(result, QStringList{QStringLiteral("region_id")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("db_name")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("table_name")});
    const int iIndex = findColumnIndex(result, QStringList{QStringLiteral("index_name")});
    const int iSize = findColumnIndex(result, QStringList{QStringLiteral("approximate_size")});
    const int iKeys = findColumnIndex(result, QStringList{QStringLiteral("approximate_keys")});
    const int iWritten = findColumnIndex(result, QStringList{QStringLiteral("written_bytes")});
    const int iRead = findColumnIndex(result, QStringList{QStringLiteral("read_bytes")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TidbRegionStatus info;
        info.regionId = int64Cell(row, iRegion);
        info.dbName = stringCell(row, iDb);
        info.tableName = stringCell(row, iTable);
        info.indexName = stringCell(row, iIndex);
        info.approximateSize = int64Cell(row, iSize);
        info.approximateKeys = int64Cell(row, iKeys);
        info.writtenBytes = int64Cell(row, iWritten);
        info.readBytes = int64Cell(row, iRead);
        out.append(info);
    }
    return out;
}

QString buildTidbHotRegionsSql(const QString &typeFilter, int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    const QString normalized = typeFilter.trimmed().toLower();
    if (!normalized.isEmpty() && normalized != QLatin1String("all") &&
        normalized != QLatin1String("read") && normalized != QLatin1String("write")) {
        throw std::runtime_error(
            trText(QStringLiteral("热点类型仅支持 read 或 write")).toStdString());
    }

    QString sql = QStringLiteral(
        "SELECT TYPE, TABLE_NAME, INDEX_NAME, REGION_ID, STORE_ID,\n"
        "       IS_LEADER, FLOW_BYTES, FLOW_KEYS, HOT_DEGREE\n"
        "FROM INFORMATION_SCHEMA.TIDB_HOT_REGIONS");
    if (normalized == QLatin1String("read") || normalized == QLatin1String("write")) {
        sql += QStringLiteral("\nWHERE TYPE = '%1'").arg(normalized);
    }
    sql += QStringLiteral("\nORDER BY HOT_DEGREE DESC, FLOW_BYTES DESC\nLIMIT %1;").arg(boundedLimit);
    return sql;
}

QVector<TidbHotRegionInfo> parseTidbHotRegions(const QueryResult &result) {
    QVector<TidbHotRegionInfo> out;
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("table_name")});
    const int iIndex = findColumnIndex(result, QStringList{QStringLiteral("index_name")});
    const int iRegion = findColumnIndex(result, QStringList{QStringLiteral("region_id")});
    const int iStore = findColumnIndex(result, QStringList{QStringLiteral("store_id")});
    const int iLeader = findColumnIndex(result, QStringList{QStringLiteral("is_leader")});
    const int iFlowBytes = findColumnIndex(result, QStringList{QStringLiteral("flow_bytes")});
    const int iFlowKeys = findColumnIndex(result, QStringList{QStringLiteral("flow_keys")});
    const int iDegree = findColumnIndex(result, QStringList{QStringLiteral("hot_degree")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TidbHotRegionInfo info;
        info.type = stringCell(row, iType);
        info.tableName = stringCell(row, iTable);
        info.indexName = stringCell(row, iIndex);
        info.regionId = int64Cell(row, iRegion);
        info.storeId = int64Cell(row, iStore);
        info.isLeader = boolCell(row, iLeader);
        info.flowBytes = int64Cell(row, iFlowBytes);
        info.flowKeys = int64Cell(row, iFlowKeys);
        info.hotDegree = int64Cell(row, iDegree);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. Slow SQL & Execution Analysis
// ---------------------------------------------------------------------------

QString buildTidbStatementsSummarySql(const QString &schemaFilter,
                                      const QString &sortBy,
                                      int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    const QString sortKey = sortBy.trimmed().toLower();
    QString orderExpr = QStringLiteral("AVG_LATENCY DESC");
    if (sortKey == QLatin1String("max_latency"))
        orderExpr = QStringLiteral("MAX_LATENCY DESC");
    else if (sortKey == QLatin1String("exec_count"))
        orderExpr = QStringLiteral("EXEC_COUNT DESC");
    else if (sortKey == QLatin1String("avg_mem"))
        orderExpr = QStringLiteral("AVG_MEM DESC");
    else if (sortKey == QLatin1String("avg_processed_keys"))
        orderExpr = QStringLiteral("AVG_PROCESSED_KEYS DESC");

    QString sql = QStringLiteral(
        "SELECT DIGEST, DIGEST_TEXT, EXEC_COUNT,\n"
        "       AVG_LATENCY / 1000000.0 AS avg_latency_ms,\n"
        "       MAX_LATENCY / 1000000.0 AS max_latency_ms,\n"
        "       AVG_MEM, AVG_COP_TASKS, AVG_TOTAL_KEYS, AVG_PROCESSED_KEYS, SCHEMA_NAME\n"
        "FROM INFORMATION_SCHEMA.STATEMENTS_SUMMARY");
    const QString schemaTrimmed = schemaFilter.trimmed();
    if (!schemaTrimmed.isEmpty()) {
        sql += QStringLiteral("\nWHERE SCHEMA_NAME = %1")
                   .arg(quoteStringLiteral(schemaTrimmed, trText(QStringLiteral("Schema 名称"))));
    }
    sql += QStringLiteral("\nORDER BY %1\nLIMIT %2;").arg(orderExpr).arg(boundedLimit);
    return sql;
}

QVector<TidbStatementSummary> parseTidbStatementsSummary(const QueryResult &result) {
    QVector<TidbStatementSummary> out;
    const int iDigest = findColumnIndex(result, QStringList{QStringLiteral("digest")});
    const int iText = findColumnIndex(result, QStringList{QStringLiteral("digest_text")});
    const int iExec = findColumnIndex(result, QStringList{QStringLiteral("exec_count")});
    const int iAvgLatMs = findColumnIndex(result, QStringList{QStringLiteral("avg_latency_ms")});
    const int iAvgLatRaw = (iAvgLatMs >= 0) ? -1 : findColumnIndex(result, QStringList{QStringLiteral("avg_latency")});
    const int iMaxLatMs = findColumnIndex(result, QStringList{QStringLiteral("max_latency_ms")});
    const int iMaxLatRaw = (iMaxLatMs >= 0) ? -1 : findColumnIndex(result, QStringList{QStringLiteral("max_latency")});
    const int iMem = findColumnIndex(result, QStringList{QStringLiteral("avg_mem")});
    const int iCop = findColumnIndex(result, QStringList{QStringLiteral("avg_cop_tasks")});
    const int iTotalKeys = findColumnIndex(result, QStringList{QStringLiteral("avg_total_keys")});
    const int iProcKeys = findColumnIndex(result, QStringList{QStringLiteral("avg_processed_keys")});
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TidbStatementSummary s;
        s.digest = stringCell(row, iDigest);
        s.digestText = stringCell(row, iText);
        s.execCount = int64Cell(row, iExec);
        s.avgLatencyMs = (iAvgLatMs >= 0) ? doubleCell(row, iAvgLatMs) : (doubleCell(row, iAvgLatRaw) / 1000000.0);
        s.maxLatencyMs = (iMaxLatMs >= 0) ? doubleCell(row, iMaxLatMs) : (doubleCell(row, iMaxLatRaw) / 1000000.0);
        s.avgMem = int64Cell(row, iMem);
        s.avgCopTasks = doubleCell(row, iCop);
        s.avgTotalKeys = doubleCell(row, iTotalKeys);
        s.avgProcessedKeys = doubleCell(row, iProcKeys);
        s.schemaName = stringCell(row, iSchema);
        out.append(s);
    }
    return out;
}

QString buildTidbSlowQuerySql(double minQueryTimeSec, int limit) {
    if (!std::isfinite(minQueryTimeSec) || minQueryTimeSec < 0.0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小查询耗时必须为非负数值")).toStdString());
    }
    const int boundedLimit = clampLimit(limit, 1, 500);
    QString sql = QStringLiteral(
        "SELECT Query_time, Process_time, Wait_time, Mem_max, Query\n"
        "FROM INFORMATION_SCHEMA.SLOW_QUERY");
    if (minQueryTimeSec > 0.0) {
        sql += QStringLiteral("\nWHERE Query_time >= %1")
                   .arg(QString::number(minQueryTimeSec, 'f', 3));
    }
    sql += QStringLiteral("\nORDER BY Query_time DESC\nLIMIT %1;").arg(boundedLimit);
    return sql;
}

QVector<TidbSlowQueryInfo> parseTidbSlowQuery(const QueryResult &result) {
    QVector<TidbSlowQueryInfo> out;
    const int iQueryTime = findColumnIndex(result, QStringList{QStringLiteral("query_time")});
    const int iProcTime = findColumnIndex(result, QStringList{QStringLiteral("process_time")});
    const int iWaitTime = findColumnIndex(result, QStringList{QStringLiteral("wait_time")});
    const int iMemMax = findColumnIndex(result, QStringList{QStringLiteral("mem_max")});
    const int iQuery = findColumnIndex(result, QStringList{QStringLiteral("query")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TidbSlowQueryInfo info;
        info.queryTime = doubleCell(row, iQueryTime);
        info.processTime = doubleCell(row, iProcTime);
        info.waitTime = doubleCell(row, iWaitTime);
        info.memMax = int64Cell(row, iMemMax);
        info.query = stringCell(row, iQuery);
        out.append(info);
    }
    return out;
}

QString buildTidbExplainAnalyzeSql(const QString &sql) {
    if (containsControlChars(sql, true)) {
        throw std::runtime_error(
            trText(QStringLiteral("SQL 语句包含非法控制字符")).toStdString());
    }
    QString trimmed = sql.trimmed();
    while (trimmed.endsWith(QLatin1Char(';')))
        trimmed.chop(1);
    trimmed = trimmed.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("SQL 语句不能为空")).toStdString());
    }
    if (hasUnquotedSemicolon(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("EXPLAIN ANALYZE 仅支持单条 SQL 语句")).toStdString());
    }
    return QStringLiteral("EXPLAIN ANALYZE %1;").arg(trimmed);
}

// ---------------------------------------------------------------------------
// 4. TiFlash Replicas & DDL Jobs
// ---------------------------------------------------------------------------

QString buildTidbTiFlashReplicaSql(const QString &schemaFilter) {
    QString sql = QStringLiteral(
        "SELECT TABLE_SCHEMA, TABLE_NAME, REPLICA_COUNT, LOCATION_LABELS, AVAILABLE, PROGRESS\n"
        "FROM INFORMATION_SCHEMA.TIFLASH_REPLICA");
    const QString schemaTrimmed = schemaFilter.trimmed();
    if (!schemaTrimmed.isEmpty()) {
        sql += QStringLiteral("\nWHERE TABLE_SCHEMA = %1")
                   .arg(quoteStringLiteral(schemaTrimmed, trText(QStringLiteral("Schema 名称"))));
    }
    sql += QStringLiteral("\nORDER BY TABLE_SCHEMA, TABLE_NAME;");
    return sql;
}

QVector<TidbTiFlashReplicaInfo> parseTidbTiFlashReplicas(const QueryResult &result) {
    QVector<TidbTiFlashReplicaInfo> out;
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("table_schema")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("table_name")});
    const int iCount = findColumnIndex(result, QStringList{QStringLiteral("replica_count")});
    const int iLabels = findColumnIndex(result, QStringList{QStringLiteral("location_labels")});
    const int iAvail = findColumnIndex(result, QStringList{QStringLiteral("available")});
    const int iProgress = findColumnIndex(result, QStringList{QStringLiteral("progress")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TidbTiFlashReplicaInfo info;
        info.tableSchema = stringCell(row, iSchema);
        info.tableName = stringCell(row, iTable);
        info.replicaCount = intCell(row, iCount);
        info.locationLabels = stringCell(row, iLabels);
        info.available = boolCell(row, iAvail);
        info.progress = doubleCell(row, iProgress);
        out.append(info);
    }
    return out;
}

QString buildTidbSetTiFlashReplicaSql(const QString &schemaName,
                                      const QString &tableName,
                                      int replicaCount,
                                      const QString &locationLabels) {
    if (replicaCount < 0 || replicaCount > 10) {
        throw std::runtime_error(
            trText(QStringLiteral("TiFlash 副本数必须在 0 到 10 之间")).toStdString());
    }
    const QString quotedSchema = quoteTidbIdentifier(schemaName, trText(QStringLiteral("数据库名称")));
    const QString quotedTable = quoteTidbIdentifier(tableName, trText(QStringLiteral("表名")));

    QString sql = QStringLiteral("ALTER TABLE %1.%2 SET TIFLASH REPLICA %3")
                      .arg(quotedSchema, quotedTable)
                      .arg(replicaCount);
    const QString labelsTrimmed = locationLabels.trimmed();
    if (!labelsTrimmed.isEmpty() && replicaCount > 0) {
        sql += QStringLiteral(" LOCATION LABELS %1")
                   .arg(quoteStringLiteral(labelsTrimmed, trText(QStringLiteral("位置标签"))));
    }
    sql += QLatin1Char(';');
    return sql;
}

QString buildTidbShowDdlJobsSql(int limit) {
    const int boundedLimit = clampLimit(limit, 1, 200);
    return QStringLiteral("ADMIN SHOW DDL JOBS %1;").arg(boundedLimit);
}

QVector<TidbDdlJobInfo> parseTidbDdlJobs(const QueryResult &result) {
    QVector<TidbDdlJobInfo> out;
    const int iJobId = findColumnIndex(result, QStringList{QStringLiteral("job_id")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("db_name")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("table_name")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("job_type")});
    const int iSchemaState = findColumnIndex(result, QStringList{QStringLiteral("schema_state")});
    const int iSchemaId = findColumnIndex(result, QStringList{QStringLiteral("schema_id")});
    const int iTableId = findColumnIndex(result, QStringList{QStringLiteral("table_id")});
    const int iRowCount = findColumnIndex(result, QStringList{QStringLiteral("row_count")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("start_time")});
    const int iEnd = findColumnIndex(result, QStringList{QStringLiteral("end_time")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TidbDdlJobInfo job;
        job.jobId = int64Cell(row, iJobId);
        job.dbName = stringCell(row, iDb);
        job.tableName = stringCell(row, iTable);
        job.jobType = stringCell(row, iType);
        job.schemaState = stringCell(row, iSchemaState);
        job.schemaId = int64Cell(row, iSchemaId);
        job.tableId = int64Cell(row, iTableId);
        job.rowCount = int64Cell(row, iRowCount);
        job.startTime = stringCell(row, iStart);
        job.endTime = stringCell(row, iEnd);
        job.state = stringCell(row, iState);
        out.append(job);
    }
    return out;
}

QString buildTidbCancelDdlJobSql(qint64 jobId) {
    if (jobId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("DDL 作业 ID 必须为正整数")).toStdString());
    }
    return QStringLiteral("ADMIN CANCEL DDL JOBS %1;").arg(jobId);
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeTidbDbaSql(const ConnectionProfile &profile,
                              const QString &sql,
                              const Cancellation &cancel,
                              QueryLimits limits) {
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

QVector<TidbClusterNodeInfo> fetchTidbClusterInfo(const ConnectionProfile &profile,
                                                  const Cancellation &cancel,
                                                  QString *errorOut) {
    const QueryResult res = runBoundedQuery(profile, buildTidbClusterInfoSql(), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTidbClusterInfo(res);
}

QVector<TidbStoreStatus> fetchTidbStoreStatus(const ConnectionProfile &profile,
                                              const Cancellation &cancel,
                                              QString *errorOut) {
    const QueryResult res = runBoundedQuery(profile, buildTidbStoreStatusSql(), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTidbStoreStatus(res);
}

QVector<TidbRegionStatus> fetchTidbRegionStatus(const ConnectionProfile &profile,
                                                const QString &dbName,
                                                const QString &tableName,
                                                int limit,
                                                const Cancellation &cancel,
                                                QString *errorOut) {
    QString sql;
    try {
        sql = buildTidbRegionStatusSql(dbName, tableName, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTidbRegionStatus(res);
}

QVector<TidbHotRegionInfo> fetchTidbHotRegions(const ConnectionProfile &profile,
                                               const QString &typeFilter,
                                               int limit,
                                               const Cancellation &cancel,
                                               QString *errorOut) {
    QString sql;
    try {
        sql = buildTidbHotRegionsSql(typeFilter, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTidbHotRegions(res);
}

QVector<TidbStatementSummary> fetchTidbStatementsSummary(const ConnectionProfile &profile,
                                                         const QString &schemaFilter,
                                                         const QString &sortBy,
                                                         int limit,
                                                         const Cancellation &cancel,
                                                         QString *errorOut) {
    QString sql;
    try {
        sql = buildTidbStatementsSummarySql(schemaFilter, sortBy, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTidbStatementsSummary(res);
}

QVector<TidbSlowQueryInfo> fetchTidbSlowQuery(const ConnectionProfile &profile,
                                              double minQueryTimeSec,
                                              int limit,
                                              const Cancellation &cancel,
                                              QString *errorOut) {
    QString sql;
    try {
        sql = buildTidbSlowQuerySql(minQueryTimeSec, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTidbSlowQuery(res);
}

QVector<TidbTiFlashReplicaInfo> fetchTidbTiFlashReplicas(const ConnectionProfile &profile,
                                                         const QString &schemaFilter,
                                                         const Cancellation &cancel,
                                                         QString *errorOut) {
    QString sql;
    try {
        sql = buildTidbTiFlashReplicaSql(schemaFilter);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTidbTiFlashReplicas(res);
}

QVector<TidbDdlJobInfo> fetchTidbDdlJobs(const ConnectionProfile &profile,
                                         int limit,
                                         const Cancellation &cancel,
                                         QString *errorOut) {
    const QueryResult res = runBoundedQuery(profile, buildTidbShowDdlJobsSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTidbDdlJobs(res);
}

} // namespace quesail
