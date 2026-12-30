// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/db2_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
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

void ensureSafeCliToken(const QString &value, const QString &label, bool required) {
    ensureValidSingleLine(value, label, required);
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty())
        return;
    static const QRegularExpression badChars(QStringLiteral("[;&|`$<>\\r\\n]"));
    if (badChars.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法命令行特殊字符")).arg(label).toStdString());
    }
}

QString quoteCliArg(const QString &value, const QString &label) {
    ensureSafeCliToken(value, label, true);
    QString trimmed = value.trimmed();
    if (trimmed.contains(QLatin1Char(' ')) || trimmed.contains(QLatin1Char('"'))) {
        trimmed.replace(QLatin1Char('"'), QStringLiteral("\\\""));
        return QLatin1Char('"') + trimmed + QLatin1Char('"');
    }
    return trimmed;
}

QString wrapAdminCmd(const QString &command) {
    QString escaped = command;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("CALL SYSPROC.ADMIN_CMD('%1');").arg(escaped);
}

QString formatQualifiedTable(const QString &schema, const QString &table) {
    const QString quotedTable = quoteDb2Identifier(table, trText(QStringLiteral("表名")));
    if (schema.trimmed().isEmpty())
        return quotedTable;
    return quoteDb2Identifier(schema, trText(QStringLiteral("模式名")))
        + QLatin1Char('.') + quotedTable;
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
    return v.toString().trimmed();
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
    const QString s = v.toString().trimmed().toUpper();
    return s == QLatin1String("Y") || s == QLatin1String("YES") ||
           s == QLatin1String("TRUE") || s == QLatin1String("1") ||
           s == QLatin1String("ON");
}

double computeHitRatio(qint64 logicalReads, qint64 physicalReads) {
    if (logicalReads <= 0)
        return 100.0;
    const double ratio = (1.0 - static_cast<double>(physicalReads) / static_cast<double>(logicalReads)) * 100.0;
    if (!std::isfinite(ratio))
        return 0.0;
    return std::max(0.0, std::min(100.0, std::round(ratio * 100.0) / 100.0));
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

bool isStatsStale(const QString &statsTimeText, int staleDays) {
    if (statsTimeText.trimmed().isEmpty())
        return true;
    if (staleDays <= 0)
        return false;
    QString normalized = statsTimeText.trimmed();
    // Handle Db2 TIMESTAMP format: YYYY-MM-DD-HH.MM.SS or ISO format
    QDateTime dt = QDateTime::fromString(normalized.left(19), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (!dt.isValid())
        dt = QDateTime::fromString(normalized.left(19), QStringLiteral("yyyy-MM-dd-HH.mm.ss"));
    if (!dt.isValid())
        dt = QDateTime::fromString(normalized.left(10), QStringLiteral("yyyy-MM-dd"));
    if (!dt.isValid())
        return false;
    return dt.daysTo(QDateTime::currentDateTime()) >= staleDays;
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
            err.error = trText(QStringLiteral("无法创建 Db2 数据库会话"));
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
        err.error = trText(QStringLiteral("执行 Db2 DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Identifier & Literal Validation / Quoting
// ---------------------------------------------------------------------------

QString quoteDb2Identifier(const QString &identifier, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    ensureValidSingleLine(identifier, fieldLabel, true);
    QString trimmed = identifier.trimmed();
    if (int(trimmed.size()) > 128) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过 128 个字符限制")).arg(fieldLabel).toStdString());
    }
    trimmed.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + trimmed + QLatin1Char('"');
}

QString quoteDb2StringLiteral(const QString &value, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("文本参数")) : label;
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(fieldLabel).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString redactDb2PasswordArgs(const QString &command) {
    QString out = command;
    static const QRegularExpression usingRe(
        QStringLiteral(R"((\busing\s+)("[^"]*"|'[^']*'|\S+))"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(usingRe, QStringLiteral("\\1<PASSWORD>"));
    static const QRegularExpression dashPRe(
        QStringLiteral(R"((?:^|\s)(-p\s+)("[^"]*"|'[^']*'|\S+))"));
    QRegularExpressionMatch m = dashPRe.match(out);
    while (m.hasMatch()) {
        out.replace(m.capturedStart(2), m.capturedLength(2), QStringLiteral("<PASSWORD>"));
        m = dashPRe.match(out, m.capturedStart(2) + 10);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 1. Tablespaces & Bufferpools
// ---------------------------------------------------------------------------

QString buildDb2TablespaceUtilizationSql(const QString &tbspFilter, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    QStringList sqlLines;
    sqlLines.append(QStringLiteral(
        "SELECT TBSP_NAME, TBSP_ID, TBSP_TYPE, TBSP_CONTENT_TYPE, TBSP_STATE, "
        "TBSP_PAGE_SIZE, TBSP_TOTAL_PAGES, TBSP_USED_PAGES, TBSP_FREE_PAGES, "
        "TBSP_UTILIZATION_PERCENT, TBSP_TOTAL_SIZE_KB, TBSP_USED_SIZE_KB, "
        "TBSP_AUTO_RESIZE_ENABLED"));
    sqlLines.append(QStringLiteral("FROM SYSIBMADM.TBSP_UTILIZATION"));
    const QString filter = tbspFilter.trimmed();
    if (!filter.isEmpty()) {
        sqlLines.append(QStringLiteral("WHERE UPPER(TBSP_NAME) LIKE UPPER(%1)")
                            .arg(quoteDb2StringLiteral(QLatin1Char('%') + filter + QLatin1Char('%'),
                                                       trText(QStringLiteral("表空间过滤条件")))));
    }
    sqlLines.append(QStringLiteral("ORDER BY TBSP_UTILIZATION_PERCENT DESC, TBSP_NAME ASC"));
    sqlLines.append(QStringLiteral("FETCH FIRST %1 ROWS ONLY;").arg(bounded));
    return sqlLines.join(QLatin1Char('\n'));
}

QString buildDb2MonGetTablespaceSql(const QString &tbspFilter, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    const QString filter = tbspFilter.trimmed();
    const QString arg = filter.isEmpty()
        ? QStringLiteral("''")
        : quoteDb2StringLiteral(filter.toUpper(), trText(QStringLiteral("表空间名称")));
    return QStringLiteral(
               "SELECT TBSP_NAME, TBSP_ID, TBSP_TYPE, TBSP_CONTENT_TYPE, TBSP_STATE, "
               "TBSP_PAGE_SIZE, TBSP_TOTAL_PAGES, TBSP_USED_PAGES, TBSP_FREE_PAGES, "
               "TBSP_RECLAIMABLE_SPACE_ENABLED\n"
               "FROM TABLE(MON_GET_TABLESPACE(%1, -2))\n"
               "ORDER BY TBSP_USED_PAGES DESC, TBSP_NAME ASC\n"
               "FETCH FIRST %2 ROWS ONLY;")
        .arg(arg)
        .arg(bounded);
}

QVector<Db2TablespaceInfo> parseDb2Tablespaces(const QueryResult &result) {
    QVector<Db2TablespaceInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("tbsp_name")});
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("tbsp_id")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("tbsp_type")});
    const int iContent = findColumnIndex(result, QStringList{QStringLiteral("tbsp_content_type")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("tbsp_state")});
    const int iPageSize = findColumnIndex(result, QStringList{QStringLiteral("tbsp_page_size")});
    const int iTotalPages = findColumnIndex(result, QStringList{QStringLiteral("tbsp_total_pages")});
    const int iUsedPages = findColumnIndex(result, QStringList{QStringLiteral("tbsp_used_pages")});
    const int iFreePages = findColumnIndex(result, QStringList{QStringLiteral("tbsp_free_pages")});
    const int iUtilPct = findColumnIndex(result, QStringList{QStringLiteral("tbsp_utilization_percent")});
    const int iTotalKb = findColumnIndex(result, QStringList{QStringLiteral("tbsp_total_size_kb")});
    const int iUsedKb = findColumnIndex(result, QStringList{QStringLiteral("tbsp_used_size_kb")});
    const int iAutoResize = findColumnIndex(result, QStringList{QStringLiteral("tbsp_auto_resize_enabled")});
    const int iReclaim = findColumnIndex(result, QStringList{QStringLiteral("tbsp_reclaimable_space_enabled")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Db2TablespaceInfo info;
        info.tbspName = stringCell(row, iName);
        info.tbspId = int64Cell(row, iId);
        info.tbspType = stringCell(row, iType);
        info.tbspContentType = stringCell(row, iContent);
        info.tbspState = stringCell(row, iState);
        info.pageSize = int64Cell(row, iPageSize);
        info.totalPages = int64Cell(row, iTotalPages);
        info.usedPages = int64Cell(row, iUsedPages);
        info.freePages = int64Cell(row, iFreePages);
        if (iFreePages < 0 && info.totalPages >= info.usedPages)
            info.freePages = info.totalPages - info.usedPages;
        if (iUtilPct >= 0) {
            info.utilizationPct = doubleCell(row, iUtilPct);
        } else if (info.totalPages > 0) {
            info.utilizationPct = std::round(
                (static_cast<double>(info.usedPages) / static_cast<double>(info.totalPages)) * 10000.0) / 100.0;
        }
        info.totalSizeKb = (iTotalKb >= 0)
            ? int64Cell(row, iTotalKb)
            : (info.pageSize > 0 ? (info.totalPages * info.pageSize) / 1024 : 0);
        info.usedSizeKb = (iUsedKb >= 0)
            ? int64Cell(row, iUsedKb)
            : (info.pageSize > 0 ? (info.usedPages * info.pageSize) / 1024 : 0);
        info.autoResizeEnabled = boolCell(row, iAutoResize);
        info.reclaimableSpaceEnabled = boolCell(row, iReclaim);
        out.append(info);
    }
    return out;
}

QString buildDb2BufferpoolSql(const QString &bpFilter, int limit) {
    const int bounded = clampLimit(limit, 1, 200);
    const QString filter = bpFilter.trimmed();
    const QString arg = filter.isEmpty()
        ? QStringLiteral("''")
        : quoteDb2StringLiteral(filter.toUpper(), trText(QStringLiteral("缓冲池名称")));
    return QStringLiteral(
               "SELECT BP_NAME, POOL_DATA_L_READS, POOL_DATA_P_READS, "
               "POOL_INDEX_L_READS, POOL_INDEX_P_READS, "
               "POOL_TEMP_DATA_L_READS, POOL_TEMP_DATA_P_READS, "
               "CASE WHEN POOL_DATA_L_READS > 0 THEN "
               "ROUND((1.0 - DOUBLE(POOL_DATA_P_READS) / DOUBLE(POOL_DATA_L_READS)) * 100.0, 2) "
               "ELSE 100.0 END AS DATA_HIT_RATIO_PCT, "
               "CASE WHEN POOL_INDEX_L_READS > 0 THEN "
               "ROUND((1.0 - DOUBLE(POOL_INDEX_P_READS) / DOUBLE(POOL_INDEX_L_READS)) * 100.0, 2) "
               "ELSE 100.0 END AS INDEX_HIT_RATIO_PCT, "
               "CASE WHEN (POOL_DATA_L_READS + POOL_INDEX_L_READS) > 0 THEN "
               "ROUND((1.0 - DOUBLE(POOL_DATA_P_READS + POOL_INDEX_P_READS) / "
               "DOUBLE(POOL_DATA_L_READS + POOL_INDEX_L_READS)) * 100.0, 2) "
               "ELSE 100.0 END AS OVERALL_HIT_RATIO_PCT\n"
               "FROM TABLE(MON_GET_BUFFERPOOL(%1, -2))\n"
               "ORDER BY OVERALL_HIT_RATIO_PCT ASC, BP_NAME ASC\n"
               "FETCH FIRST %2 ROWS ONLY;")
        .arg(arg)
        .arg(bounded);
}

QVector<Db2BufferpoolInfo> parseDb2Bufferpools(const QueryResult &result) {
    QVector<Db2BufferpoolInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("bp_name")});
    const int iDataL = findColumnIndex(result, QStringList{QStringLiteral("pool_data_l_reads")});
    const int iDataP = findColumnIndex(result, QStringList{QStringLiteral("pool_data_p_reads")});
    const int iIdxL = findColumnIndex(result, QStringList{QStringLiteral("pool_index_l_reads")});
    const int iIdxP = findColumnIndex(result, QStringList{QStringLiteral("pool_index_p_reads")});
    const int iTempL = findColumnIndex(result, QStringList{QStringLiteral("pool_temp_data_l_reads")});
    const int iTempP = findColumnIndex(result, QStringList{QStringLiteral("pool_temp_data_p_reads")});
    const int iDataHit = findColumnIndex(result, QStringList{QStringLiteral("data_hit_ratio_pct")});
    const int iIdxHit = findColumnIndex(result, QStringList{QStringLiteral("index_hit_ratio_pct")});
    const int iOverallHit = findColumnIndex(result, QStringList{QStringLiteral("overall_hit_ratio_pct")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Db2BufferpoolInfo info;
        info.bpName = stringCell(row, iName);
        info.dataLogicalReads = int64Cell(row, iDataL);
        info.dataPhysicalReads = int64Cell(row, iDataP);
        info.indexLogicalReads = int64Cell(row, iIdxL);
        info.indexPhysicalReads = int64Cell(row, iIdxP);
        info.tempDataLogicalReads = int64Cell(row, iTempL);
        info.tempDataPhysicalReads = int64Cell(row, iTempP);
        info.dataHitRatioPct = (iDataHit >= 0)
            ? doubleCell(row, iDataHit)
            : computeHitRatio(info.dataLogicalReads, info.dataPhysicalReads);
        info.indexHitRatioPct = (iIdxHit >= 0)
            ? doubleCell(row, iIdxHit)
            : computeHitRatio(info.indexLogicalReads, info.indexPhysicalReads);
        info.overallHitRatioPct = (iOverallHit >= 0)
            ? doubleCell(row, iOverallHit)
            : computeHitRatio(info.dataLogicalReads + info.indexLogicalReads,
                              info.dataPhysicalReads + info.indexPhysicalReads);
        out.append(info);
    }
    return out;
}

QString buildDb2AlterTablespaceSql(const Db2TablespaceResizeOptions &options) {
    const QString quotedTbsp = quoteDb2Identifier(options.tbspName, trText(QStringLiteral("表空间名称")));
    if (options.sizeValue <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("表空间调整大小必须为正整数")).toStdString());
    }
    const QString unit = options.sizeUnit.trimmed().toUpper();
    if (unit != QLatin1String("K") && unit != QLatin1String("M") &&
        unit != QLatin1String("G") && unit != QLatin1String("PAGES")) {
        throw std::runtime_error(
            trText(QStringLiteral("表空间单位仅支持 K、M、G 或 PAGES")).toStdString());
    }
    QString verb;
    switch (options.action) {
    case Db2TablespaceResizeAction::Extend: verb = QStringLiteral("EXTEND"); break;
    case Db2TablespaceResizeAction::Resize: verb = QStringLiteral("RESIZE"); break;
    case Db2TablespaceResizeAction::Reduce: verb = QStringLiteral("REDUCE"); break;
    }
    QString spec;
    if (options.allContainers) {
        spec = QStringLiteral("ALL %1 %2").arg(options.sizeValue).arg(unit);
    } else if (options.stripeSet >= 0) {
        spec = QStringLiteral("ALL %1 %2").arg(options.sizeValue).arg(unit);
        return QStringLiteral("ALTER TABLESPACE %1 %2 (%3) ON DBPARTITIONNUM (0);")
            .arg(quotedTbsp, verb, spec);
    } else {
        spec = QStringLiteral("%1 %2").arg(options.sizeValue).arg(unit);
    }
    return QStringLiteral("ALTER TABLESPACE %1 %2 (%3);").arg(quotedTbsp, verb, spec);
}

// ---------------------------------------------------------------------------
// 2. Lock Waits & Sessions
// ---------------------------------------------------------------------------

QString buildDb2LockWaitsSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT AGENT_ID, AGENT_ID_HOLDING_LK, LOCK_MODE, LOCK_MODE_REQUESTED, "
               "LOCK_OBJECT_TYPE, LOCK_NAME, LOCK_WAIT_START_TIME, TABSCHEMA, TABNAME, "
               "APPL_NAME\n"
               "FROM SYSIBMADM.LOCKWAITS\n"
               "ORDER BY LOCK_WAIT_START_TIME ASC\n"
               "FETCH FIRST %1 ROWS ONLY;")
        .arg(bounded);
}

QString buildDb2MonGetLockWaitSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT REQ_APPLICATION_HANDLE, HLD_APPLICATION_HANDLE, LOCK_MODE, "
               "LOCK_MODE_REQUESTED, LOCK_OBJECT_TYPE, LOCK_NAME, LOCK_WAIT_ELAPSED_TIME, "
               "TABSCHEMA, TABNAME, REQ_USERID, HLD_USERID, "
               "VARCHAR(REQ_STMT_TEXT, 512) AS REQ_STMT_TEXT\n"
               "FROM TABLE(MON_GET_APPL_LOCKWAIT(NULL, -2))\n"
               "ORDER BY LOCK_WAIT_ELAPSED_TIME DESC\n"
               "FETCH FIRST %1 ROWS ONLY;")
        .arg(bounded);
}

QVector<Db2LockWaitInfo> parseDb2LockWaits(const QueryResult &result) {
    QVector<Db2LockWaitInfo> out;
    const int iWaiter = findColumnIndex(result, QStringList{
        QStringLiteral("req_application_handle"), QStringLiteral("agent_id")});
    const int iHolder = findColumnIndex(result, QStringList{
        QStringLiteral("hld_application_handle"), QStringLiteral("agent_id_holding_lk")});
    const int iMode = findColumnIndex(result, QStringList{QStringLiteral("lock_mode")});
    const int iReqMode = findColumnIndex(result, QStringList{QStringLiteral("lock_mode_requested")});
    const int iObjType = findColumnIndex(result, QStringList{QStringLiteral("lock_object_type")});
    const int iLockName = findColumnIndex(result, QStringList{QStringLiteral("lock_name")});
    const int iElapsed = findColumnIndex(result, QStringList{QStringLiteral("lock_wait_elapsed_time")});
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("tabschema")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("tabname")});
    const int iReqAuth = findColumnIndex(result, QStringList{
        QStringLiteral("req_userid"), QStringLiteral("appl_name")});
    const int iHoldAuth = findColumnIndex(result, QStringList{QStringLiteral("hld_userid")});
    const int iStmt = findColumnIndex(result, QStringList{QStringLiteral("req_stmt_text")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Db2LockWaitInfo info;
        info.agentId = int64Cell(row, iWaiter);
        info.agentIdHoldingLk = int64Cell(row, iHolder);
        info.lockMode = stringCell(row, iMode);
        info.lockModeRequested = stringCell(row, iReqMode);
        info.lockObjectType = stringCell(row, iObjType);
        info.lockName = stringCell(row, iLockName);
        info.lockWaitElapsedMs = int64Cell(row, iElapsed);
        info.tabSchema = stringCell(row, iSchema);
        info.tabName = stringCell(row, iTable);
        info.reqAuthId = stringCell(row, iReqAuth);
        info.holdAuthId = stringCell(row, iHoldAuth);
        info.reqStmtText = stringCell(row, iStmt);
        out.append(info);
    }
    return out;
}

QString buildDb2ConnectionsSql(const QString &authIdFilter, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    QStringList lines;
    lines.append(QStringLiteral(
        "SELECT APPLICATION_HANDLE, APPLICATION_NAME, APPLICATION_ID, SESSION_AUTH_ID, "
        "CLIENT_WRKSTNNAME, CLIENT_PID, CONNECTION_START_TIME, CLIENT_APPLNAME, "
        "ROWS_READ, ROWS_RETURNED, TOTAL_CPU_TIME"));
    lines.append(QStringLiteral("FROM TABLE(MON_GET_CONNECTION(NULL, -2))"));
    const QString filter = authIdFilter.trimmed();
    if (!filter.isEmpty()) {
        lines.append(QStringLiteral("WHERE UPPER(SESSION_AUTH_ID) = UPPER(%1)")
                         .arg(quoteDb2StringLiteral(filter, trText(QStringLiteral("认证用户")))));
    }
    lines.append(QStringLiteral("ORDER BY TOTAL_CPU_TIME DESC, APPLICATION_HANDLE ASC"));
    lines.append(QStringLiteral("FETCH FIRST %1 ROWS ONLY;").arg(bounded));
    return lines.join(QLatin1Char('\n'));
}

QVector<Db2ConnectionInfo> parseDb2Connections(const QueryResult &result) {
    QVector<Db2ConnectionInfo> out;
    const int iHandle = findColumnIndex(result, QStringList{QStringLiteral("application_handle")});
    const int iAppName = findColumnIndex(result, QStringList{QStringLiteral("application_name")});
    const int iAppId = findColumnIndex(result, QStringList{QStringLiteral("application_id")});
    const int iAuth = findColumnIndex(result, QStringList{QStringLiteral("session_auth_id")});
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("client_wrkstnname")});
    const int iPid = findColumnIndex(result, QStringList{QStringLiteral("client_pid")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("connection_start_time")});
    const int iClientAppl = findColumnIndex(result, QStringList{QStringLiteral("client_applname")});
    const int iRowsRead = findColumnIndex(result, QStringList{QStringLiteral("rows_read")});
    const int iRowsRet = findColumnIndex(result, QStringList{QStringLiteral("rows_returned")});
    const int iCpu = findColumnIndex(result, QStringList{QStringLiteral("total_cpu_time")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Db2ConnectionInfo info;
        info.applicationHandle = int64Cell(row, iHandle);
        info.applicationName = stringCell(row, iAppName);
        info.applicationId = stringCell(row, iAppId);
        info.sessionAuthId = stringCell(row, iAuth);
        info.clientHost = stringCell(row, iHost);
        info.clientPid = int64Cell(row, iPid);
        info.connectionStartTime = stringCell(row, iStart);
        info.clientApplName = stringCell(row, iClientAppl);
        info.rowsRead = int64Cell(row, iRowsRead);
        info.rowsReturned = int64Cell(row, iRowsRet);
        info.totalCpuTime = int64Cell(row, iCpu);
        out.append(info);
    }
    return out;
}

QString buildDb2ForceApplicationSql(qint64 applicationHandle) {
    if (applicationHandle <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("应用句柄必须为正整数")).toStdString());
    }
    return wrapAdminCmd(QStringLiteral("FORCE APPLICATION (%1)").arg(applicationHandle));
}

QString buildDb2ForceApplicationCli(qint64 applicationHandle) {
    if (applicationHandle <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("应用句柄必须为正整数")).toStdString());
    }
    return QStringLiteral("db2 \"force application (%1)\"").arg(applicationHandle);
}

// ---------------------------------------------------------------------------
// 3. Statistics & Reorg Maintenance
// ---------------------------------------------------------------------------

QString buildDb2TableMaintenanceScanSql(const QString &schemaFilter,
                                        int staleDays,
                                        double minOverflowPct,
                                        int limit) {
    const int boundedLimit = clampLimit(limit, 1, 500);
    const int safeDays = clampLimit(staleDays, 0, 3650);
    if (!std::isfinite(minOverflowPct) || minOverflowPct < 0.0 || minOverflowPct > 100.0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小溢出比例必须在 0 到 100 之间")).toStdString());
    }

    QStringList lines;
    lines.append(QStringLiteral(
        "SELECT TABSCHEMA, TABNAME, CARD, NPAGES, FPAGES, OVERFLOW, STATS_TIME, "
        "CASE WHEN CARD > 0 THEN ROUND(DOUBLE(OVERFLOW) * 100.0 / DOUBLE(CARD), 2) "
        "ELSE 0.0 END AS OVERFLOW_RATIO_PCT"));
    lines.append(QStringLiteral("FROM SYSCAT.TABLES"));
    lines.append(QStringLiteral("WHERE TYPE = 'T'"));
    const QString schema = schemaFilter.trimmed();
    if (!schema.isEmpty()) {
        lines.append(QStringLiteral("  AND UPPER(TABSCHEMA) = UPPER(%1)")
                         .arg(quoteDb2StringLiteral(schema, trText(QStringLiteral("模式名")))));
    } else {
        lines.append(QStringLiteral("  AND TABSCHEMA NOT LIKE 'SYS%'"));
    }
    lines.append(QStringLiteral(
                     "  AND (STATS_TIME IS NULL OR STATS_TIME < CURRENT TIMESTAMP - %1 DAYS "
                     "OR (CARD > 0 AND (DOUBLE(OVERFLOW) * 100.0 / DOUBLE(CARD)) >= %2))")
                     .arg(safeDays)
                     .arg(QString::number(minOverflowPct, 'f', 2)));
    lines.append(QStringLiteral("ORDER BY OVERFLOW_RATIO_PCT DESC, STATS_TIME ASC NULLS FIRST"));
    lines.append(QStringLiteral("FETCH FIRST %1 ROWS ONLY;").arg(boundedLimit));
    return lines.join(QLatin1Char('\n'));
}

QVector<Db2TableMaintenanceInfo> parseDb2TableMaintenance(const QueryResult &result,
                                                          int staleDays,
                                                          double minOverflowPct) {
    QVector<Db2TableMaintenanceInfo> out;
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("tabschema")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("tabname")});
    const int iCard = findColumnIndex(result, QStringList{QStringLiteral("card")});
    const int iNpages = findColumnIndex(result, QStringList{QStringLiteral("npages")});
    const int iFpages = findColumnIndex(result, QStringList{QStringLiteral("fpages")});
    const int iOverflow = findColumnIndex(result, QStringList{QStringLiteral("overflow")});
    const int iStatsTime = findColumnIndex(result, QStringList{QStringLiteral("stats_time")});
    const int iRatio = findColumnIndex(result, QStringList{QStringLiteral("overflow_ratio_pct")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Db2TableMaintenanceInfo info;
        info.tabSchema = stringCell(row, iSchema);
        info.tabName = stringCell(row, iName);
        info.card = int64Cell(row, iCard);
        info.npages = int64Cell(row, iNpages);
        info.fpages = int64Cell(row, iFpages);
        info.overflow = int64Cell(row, iOverflow);
        info.statsTime = stringCell(row, iStatsTime);
        if (iRatio >= 0) {
            info.overflowRatioPct = doubleCell(row, iRatio);
        } else if (info.card > 0) {
            info.overflowRatioPct = std::round(
                (static_cast<double>(info.overflow) * 100.0 / static_cast<double>(info.card)) * 100.0) / 100.0;
        }
        info.needsRunstats = info.card < 0 || isStatsStale(info.statsTime, staleDays);
        info.needsReorg = info.overflow > 0 && info.overflowRatioPct >= minOverflowPct;
        out.append(info);
    }
    return out;
}

QString buildDb2RunstatsSql(const Db2RunstatsOptions &options) {
    const QString qualified = formatQualifiedTable(options.tabSchema, options.tabName);
    QStringList parts;
    parts.append(QStringLiteral("RUNSTATS ON TABLE %1").arg(qualified));
    if (options.withDistribution && options.detailedIndexesAll) {
        parts.append(options.sampledDetailed
                         ? QStringLiteral("WITH DISTRIBUTION AND SAMPLED DETAILED INDEXES ALL")
                         : QStringLiteral("WITH DISTRIBUTION AND DETAILED INDEXES ALL"));
    } else if (options.withDistribution) {
        parts.append(QStringLiteral("WITH DISTRIBUTION"));
    } else if (options.detailedIndexesAll) {
        parts.append(options.sampledDetailed
                         ? QStringLiteral("AND SAMPLED DETAILED INDEXES ALL")
                         : QStringLiteral("AND DETAILED INDEXES ALL"));
    }
    if (options.allowWriteAccess)
        parts.append(QStringLiteral("ALLOW WRITE ACCESS"));
    else
        parts.append(QStringLiteral("ALLOW READ ACCESS"));
    return wrapAdminCmd(parts.join(QLatin1Char(' ')));
}

QString buildDb2ReorgTableSql(const Db2ReorgOptions &options) {
    const QString qualified = formatQualifiedTable(options.tabSchema, options.tabName);
    QStringList parts;
    if (options.indexesOnly) {
        parts.append(QStringLiteral("REORG INDEXES ALL FOR TABLE %1").arg(qualified));
        if (options.cleanupOnly)
            parts.append(QStringLiteral("CLEANUP ONLY ALL"));
        parts.append(options.allowWriteAccess
                         ? QStringLiteral("ALLOW WRITE ACCESS")
                         : QStringLiteral("ALLOW READ ACCESS"));
    } else {
        parts.append(QStringLiteral("REORG TABLE %1").arg(qualified));
        if (options.inplace) {
            parts.append(QStringLiteral("INPLACE"));
            parts.append(options.allowWriteAccess
                             ? QStringLiteral("ALLOW WRITE ACCESS")
                             : QStringLiteral("ALLOW READ ACCESS"));
        } else {
            parts.append(options.allowWriteAccess
                             ? QStringLiteral("ALLOW READ ACCESS")
                             : QStringLiteral("ALLOW NO ACCESS"));
            if (!options.useTempTbsp.trimmed().isEmpty()) {
                parts.append(QStringLiteral("USE %1")
                                 .arg(quoteDb2Identifier(options.useTempTbsp,
                                                         trText(QStringLiteral("临时表空间")))));
            }
        }
    }
    return wrapAdminCmd(parts.join(QLatin1Char(' ')));
}

// ---------------------------------------------------------------------------
// 4. Backup History & Import / Export Wizard
// ---------------------------------------------------------------------------

QString buildDb2BackupHistorySql(int limit) {
    const int bounded = clampLimit(limit, 1, 200);
    return QStringLiteral(
               "SELECT START_TIME, END_TIME, OPERATION, OPERATIONTYPE, OBJECTTYPE, "
               "LOCATION, DEVICETYPE, TBSPNAMES, SQLCODE, SQLWARN, COMMENT\n"
               "FROM SYSIBMADM.DB_HISTORY\n"
               "WHERE OPERATION IN ('B', 'R')\n"
               "ORDER BY START_TIME DESC\n"
               "FETCH FIRST %1 ROWS ONLY;")
        .arg(bounded);
}

QVector<Db2BackupHistoryEntry> parseDb2BackupHistory(const QueryResult &result) {
    QVector<Db2BackupHistoryEntry> out;
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("start_time")});
    const int iEnd = findColumnIndex(result, QStringList{QStringLiteral("end_time")});
    const int iOp = findColumnIndex(result, QStringList{QStringLiteral("operation")});
    const int iOpType = findColumnIndex(result, QStringList{QStringLiteral("operationtype")});
    const int iObjType = findColumnIndex(result, QStringList{QStringLiteral("objecttype")});
    const int iLoc = findColumnIndex(result, QStringList{QStringLiteral("location")});
    const int iDev = findColumnIndex(result, QStringList{QStringLiteral("devicetype")});
    const int iTbsp = findColumnIndex(result, QStringList{QStringLiteral("tbspnames")});
    const int iSqlCode = findColumnIndex(result, QStringList{QStringLiteral("sqlcode")});
    const int iSqlWarn = findColumnIndex(result, QStringList{QStringLiteral("sqlwarn")});
    const int iComment = findColumnIndex(result, QStringList{QStringLiteral("comment")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Db2BackupHistoryEntry entry;
        entry.startTime = stringCell(row, iStart);
        entry.endTime = stringCell(row, iEnd);
        entry.operation = stringCell(row, iOp);
        entry.operationType = stringCell(row, iOpType);
        entry.objType = stringCell(row, iObjType);
        entry.location = stringCell(row, iLoc);
        entry.devType = stringCell(row, iDev);
        entry.tbspNames = stringCell(row, iTbsp);
        entry.sqlCode = intCell(row, iSqlCode);
        entry.sqlWarn = stringCell(row, iSqlWarn);
        entry.comment = stringCell(row, iComment);
        out.append(entry);
    }
    return out;
}

QString buildDb2BackupCli(const Db2BackupCommandOptions &options) {
    const QString db = quoteCliArg(options.database, trText(QStringLiteral("数据库名")));
    const QString dir = quoteCliArg(options.targetDir, trText(QStringLiteral("备份目录")));
    if (options.incremental && options.delta) {
        throw std::runtime_error(
            trText(QStringLiteral("增量备份与差异备份模式不能同时启用")).toStdString());
    }

    QStringList parts;
    parts.append(QStringLiteral("db2 backup db %1").arg(db));
    const QString user = options.user.trimmed();
    if (!user.isEmpty()) {
        parts.append(QStringLiteral("user %1 using <PASSWORD>")
                         .arg(quoteCliArg(user, trText(QStringLiteral("用户名")))));
    }
    if (options.online)
        parts.append(QStringLiteral("online"));
    if (options.incremental)
        parts.append(QStringLiteral("incremental"));
    else if (options.delta)
        parts.append(QStringLiteral("incremental delta"));
    parts.append(QStringLiteral("to %1").arg(dir));
    if (options.compress)
        parts.append(QStringLiteral("compress"));
    if (options.online && options.includeLogs)
        parts.append(QStringLiteral("include logs"));
    return redactDb2PasswordArgs(parts.join(QLatin1Char(' ')));
}

QString buildDb2RestoreCli(const Db2RestoreCommandOptions &options) {
    const QString db = quoteCliArg(options.database, trText(QStringLiteral("源数据库名")));
    const QString dir = quoteCliArg(options.sourceDir, trText(QStringLiteral("备份源目录")));

    QStringList parts;
    parts.append(QStringLiteral("db2 restore db %1").arg(db));
    const QString user = options.user.trimmed();
    if (!user.isEmpty()) {
        parts.append(QStringLiteral("user %1 using <PASSWORD>")
                         .arg(quoteCliArg(user, trText(QStringLiteral("用户名")))));
    }
    parts.append(QStringLiteral("from %1").arg(dir));
    const QString takenAt = options.takenAt.trimmed();
    if (!takenAt.isEmpty()) {
        static const QRegularExpression tsRe(QStringLiteral("^\\d{14}$"));
        if (!tsRe.match(takenAt).hasMatch()) {
            throw std::runtime_error(
                trText(QStringLiteral("备份时间戳必须为 14 位数字（YYYYMMDDHHMMSS）")).toStdString());
        }
        parts.append(QStringLiteral("taken at %1").arg(takenAt));
    }
    const QString targetDb = options.targetDatabase.trimmed();
    if (!targetDb.isEmpty()) {
        parts.append(QStringLiteral("into %1")
                         .arg(quoteCliArg(targetDb, trText(QStringLiteral("目标数据库名")))));
    }
    if (options.replaceExisting)
        parts.append(QStringLiteral("replace existing"));
    if (options.redirect)
        parts.append(QStringLiteral("redirect"));
    if (options.withoutRollingForward)
        parts.append(QStringLiteral("without rolling forward"));
    return redactDb2PasswordArgs(parts.join(QLatin1Char(' ')));
}

QString buildDb2MoveCli(const Db2MoveCommandOptions &options) {
    const QString db = quoteCliArg(options.database, trText(QStringLiteral("数据库名")));
    const QString action = options.action.trimmed().toLower();
    if (action != QLatin1String("export") && action != QLatin1String("import") &&
        action != QLatin1String("load")) {
        throw std::runtime_error(
            trText(QStringLiteral("db2move 操作仅支持 export、import 或 load")).toStdString());
    }

    QStringList parts;
    parts.append(QStringLiteral("db2move %1 %2").arg(db, action));
    if (action == QLatin1String("import") || action == QLatin1String("load")) {
        const QString mode = options.mode.trimmed().toUpper();
        if (mode != QLatin1String("REPLACE") && mode != QLatin1String("INSERT") &&
            mode != QLatin1String("CREATE") && mode != QLatin1String("REPLACE_CREATE")) {
            throw std::runtime_error(
                trText(QStringLiteral("db2move 模式仅支持 REPLACE、INSERT、CREATE 或 REPLACE_CREATE")).toStdString());
        }
        parts.append(QStringLiteral("-io %1").arg(mode));
    }

    QStringList safeSchemas;
    for (int i = 0; i < int(options.schemas.size()); ++i) {
        const QString s = options.schemas.at(i).trimmed();
        if (!s.isEmpty()) {
            ensureSafeCliToken(s, trText(QStringLiteral("模式名")), true);
            safeSchemas.append(s);
        }
    }
    if (!safeSchemas.isEmpty())
        parts.append(QStringLiteral("-sn %1").arg(safeSchemas.join(QLatin1Char(','))));

    QStringList safeTables;
    for (int i = 0; i < int(options.tables.size()); ++i) {
        const QString t = options.tables.at(i).trimmed();
        if (!t.isEmpty()) {
            ensureSafeCliToken(t, trText(QStringLiteral("表名")), true);
            safeTables.append(t);
        }
    }
    if (!safeTables.isEmpty())
        parts.append(QStringLiteral("-tn %1").arg(safeTables.join(QLatin1Char(','))));

    const QString user = options.user.trimmed();
    if (!user.isEmpty()) {
        parts.append(QStringLiteral("-u %1 -p <PASSWORD>")
                         .arg(quoteCliArg(user, trText(QStringLiteral("用户名")))));
    }
    return redactDb2PasswordArgs(parts.join(QLatin1Char(' ')));
}

QString buildDb2LoadFromCursorAdminCmdSql(const Db2DataTransferOptions &options) {
    const QString qualified = formatQualifiedTable(options.tabSchema, options.tabName);
    const QString loadAction = options.loadAction.trimmed().toUpper();
    if (loadAction != QLatin1String("INSERT") && loadAction != QLatin1String("REPLACE")) {
        throw std::runtime_error(
            trText(QStringLiteral("游标 LOAD 操作仅支持 INSERT 或 REPLACE")).toStdString());
    }
    QString selectSql = options.cursorSelectSql.trimmed();
    if (selectSql.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("游标查询 SQL 不能为空")).toStdString());
    }
    if (containsControlChars(selectSql, true) || selectSql.contains(QLatin1Char(';'))) {
        throw std::runtime_error(
            trText(QStringLiteral("游标查询 SQL 不能包含分号或非法控制字符")).toStdString());
    }
    QStringList cmd;
    cmd.append(QStringLiteral("LOAD FROM (%1) OF CURSOR").arg(selectSql));
    if (!options.modifiedBy.trimmed().isEmpty()) {
        ensureSafeCliToken(options.modifiedBy, trText(QStringLiteral("MODIFIED BY 选项")), true);
        cmd.append(QStringLiteral("MODIFIED BY %1").arg(options.modifiedBy.trimmed()));
    }
    if (!options.messageFile.trimmed().isEmpty()) {
        ensureSafeCliToken(options.messageFile, trText(QStringLiteral("消息文件")), true);
        cmd.append(QStringLiteral("MESSAGES %1")
                       .arg(quoteDb2StringLiteral(options.messageFile.trimmed(),
                                                  trText(QStringLiteral("消息文件")))));
    }
    cmd.append(QStringLiteral("%1 INTO %2").arg(loadAction, qualified));
    if (options.nonRecoverable)
        cmd.append(QStringLiteral("NONRECOVERABLE"));
    return wrapAdminCmd(cmd.join(QLatin1Char(' ')));
}

QString buildDb2ExportLoadCli(const Db2DataTransferOptions &options) {
    const QString mode = options.mode.trimmed().toUpper();
    if (mode != QLatin1String("EXPORT") && mode != QLatin1String("LOAD")) {
        throw std::runtime_error(
            trText(QStringLiteral("数据传输模式仅支持 EXPORT 或 LOAD")).toStdString());
    }
    const QString fileFormat = options.fileFormat.trimmed().toUpper();
    if (fileFormat == QLatin1String("CURSOR")) {
        if (mode != QLatin1String("LOAD")) {
            throw std::runtime_error(
                trText(QStringLiteral("CURSOR 格式仅支持 LOAD 模式")).toStdString());
        }
        const QString qualified = formatQualifiedTable(options.tabSchema, options.tabName);
        const QString loadAction = options.loadAction.trimmed().toUpper();
        if (loadAction != QLatin1String("INSERT") && loadAction != QLatin1String("REPLACE") &&
            loadAction != QLatin1String("TERMINATE")) {
            throw std::runtime_error(
                trText(QStringLiteral("LOAD 操作仅支持 INSERT、REPLACE 或 TERMINATE")).toStdString());
        }
        QString cursor = options.cursorName.trimmed();
        if (cursor.isEmpty()) cursor = QStringLiteral("Q_LOAD_CUR");
        static const QRegularExpression validCursorRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
        if (!validCursorRe.match(cursor).hasMatch()) {
            throw std::runtime_error(
                trText(QStringLiteral("游标名称格式无效")).toStdString());
        }
        QString selectSql = options.cursorSelectSql.trimmed();
        while (selectSql.endsWith(QLatin1Char(';'))) {
            selectSql.chop(1);
            selectSql = selectSql.trimmed();
        }
        if (selectSql.isEmpty()) {
            throw std::runtime_error(
                trText(QStringLiteral("游标查询 SQL 不能为空")).toStdString());
        }
        if (containsControlChars(selectSql, false) || selectSql.contains(QLatin1Char(';')) ||
            selectSql.contains(QLatin1Char('"'))) {
            throw std::runtime_error(
                trText(QStringLiteral("游标查询 SQL 不能包含分号、双引号或非法控制字符")).toStdString());
        }
        QStringList loadCmd;
        loadCmd.append(QStringLiteral("LOAD FROM %1 OF CURSOR").arg(cursor));
        if (!options.modifiedBy.trimmed().isEmpty()) {
            ensureSafeCliToken(options.modifiedBy, trText(QStringLiteral("MODIFIED BY 选项")), true);
            loadCmd.append(QStringLiteral("MODIFIED BY %1").arg(options.modifiedBy.trimmed()));
        }
        if (!options.messageFile.trimmed().isEmpty()) {
            ensureSafeCliToken(options.messageFile, trText(QStringLiteral("消息文件")), true);
            loadCmd.append(QStringLiteral("MESSAGES %1")
                               .arg(quoteDb2StringLiteral(options.messageFile.trimmed(),
                                                          trText(QStringLiteral("消息文件")))));
        }
        loadCmd.append(QStringLiteral("%1 INTO %2").arg(loadAction, qualified));
        if (options.nonRecoverable)
            loadCmd.append(QStringLiteral("NONRECOVERABLE"));
        return QStringLiteral("db2 \"DECLARE %1 CURSOR FOR %2\"\ndb2 \"%3\"")
            .arg(cursor, selectSql, loadCmd.join(QLatin1Char(' ')));
    }
    if (fileFormat != QLatin1String("DEL") && fileFormat != QLatin1String("IXF") &&
        fileFormat != QLatin1String("ASC")) {
        throw std::runtime_error(
            trText(QStringLiteral("文件格式仅支持 DEL、IXF 或 ASC")).toStdString());
    }
    const QString qualified = formatQualifiedTable(options.tabSchema, options.tabName);
    const QString filePath = quoteDb2StringLiteral(options.filePath.trimmed(),
                                                   trText(QStringLiteral("文件路径")));
    if (options.filePath.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("文件路径不能为空")).toStdString());
    }
    ensureSafeCliToken(options.filePath, trText(QStringLiteral("文件路径")), true);

    QStringList cmd;
    if (mode == QLatin1String("EXPORT")) {
        cmd.append(QStringLiteral("EXPORT TO %1 OF %2").arg(filePath, fileFormat));
        if (!options.modifiedBy.trimmed().isEmpty()) {
            ensureSafeCliToken(options.modifiedBy, trText(QStringLiteral("MODIFIED BY 选项")), true);
            cmd.append(QStringLiteral("MODIFIED BY %1").arg(options.modifiedBy.trimmed()));
        }
        if (!options.messageFile.trimmed().isEmpty()) {
            ensureSafeCliToken(options.messageFile, trText(QStringLiteral("消息文件")), true);
            cmd.append(QStringLiteral("MESSAGES %1")
                           .arg(quoteDb2StringLiteral(options.messageFile.trimmed(),
                                                      trText(QStringLiteral("消息文件")))));
        }
        cmd.append(QStringLiteral("SELECT * FROM %1").arg(qualified));
    } else {
        const QString loadAction = options.loadAction.trimmed().toUpper();
        if (loadAction != QLatin1String("INSERT") && loadAction != QLatin1String("REPLACE") &&
            loadAction != QLatin1String("TERMINATE")) {
            throw std::runtime_error(
                trText(QStringLiteral("LOAD 操作仅支持 INSERT、REPLACE 或 TERMINATE")).toStdString());
        }
        cmd.append(QStringLiteral("LOAD FROM %1 OF %2").arg(filePath, fileFormat));
        if (!options.modifiedBy.trimmed().isEmpty()) {
            ensureSafeCliToken(options.modifiedBy, trText(QStringLiteral("MODIFIED BY 选项")), true);
            cmd.append(QStringLiteral("MODIFIED BY %1").arg(options.modifiedBy.trimmed()));
        }
        if (!options.messageFile.trimmed().isEmpty()) {
            ensureSafeCliToken(options.messageFile, trText(QStringLiteral("消息文件")), true);
            cmd.append(QStringLiteral("MESSAGES %1")
                           .arg(quoteDb2StringLiteral(options.messageFile.trimmed(),
                                                      trText(QStringLiteral("消息文件")))));
        }
        cmd.append(QStringLiteral("%1 INTO %2").arg(loadAction, qualified));
        if (options.nonRecoverable)
            cmd.append(QStringLiteral("NONRECOVERABLE"));
    }
    return QStringLiteral("db2 \"%1\"").arg(cmd.join(QLatin1Char(' ')));
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeDb2DbaSql(const ConnectionProfile &profile,
                             const QString &sql,
                             const Cancellation &cancel,
                             QueryLimits limits) {
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

QVector<Db2TablespaceInfo> fetchDb2Tablespaces(const ConnectionProfile &profile,
                                               const QString &tbspFilter,
                                               bool useMonGet,
                                               int limit,
                                               const Cancellation &cancel,
                                               QString *errorOut) {
    const QString sql = useMonGet
        ? buildDb2MonGetTablespaceSql(tbspFilter, limit)
        : buildDb2TablespaceUtilizationSql(tbspFilter, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseDb2Tablespaces(res);
}

QVector<Db2BufferpoolInfo> fetchDb2Bufferpools(const ConnectionProfile &profile,
                                               const QString &bpFilter,
                                               int limit,
                                               const Cancellation &cancel,
                                               QString *errorOut) {
    const QString sql = buildDb2BufferpoolSql(bpFilter, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseDb2Bufferpools(res);
}

QVector<Db2LockWaitInfo> fetchDb2LockWaits(const ConnectionProfile &profile,
                                           bool useMonGet,
                                           int limit,
                                           const Cancellation &cancel,
                                           QString *errorOut) {
    const QString sql = useMonGet ? buildDb2MonGetLockWaitSql(limit) : buildDb2LockWaitsSql(limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseDb2LockWaits(res);
}

QVector<Db2ConnectionInfo> fetchDb2Connections(const ConnectionProfile &profile,
                                               const QString &authIdFilter,
                                               int limit,
                                               const Cancellation &cancel,
                                               QString *errorOut) {
    const QString sql = buildDb2ConnectionsSql(authIdFilter, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseDb2Connections(res);
}

QVector<Db2TableMaintenanceInfo> fetchDb2TableMaintenance(const ConnectionProfile &profile,
                                                          const QString &schemaFilter,
                                                          int staleDays,
                                                          double minOverflowPct,
                                                          int limit,
                                                          const Cancellation &cancel,
                                                          QString *errorOut) {
    const QString sql = buildDb2TableMaintenanceScanSql(schemaFilter, staleDays, minOverflowPct, limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseDb2TableMaintenance(res, staleDays, minOverflowPct);
}

QVector<Db2BackupHistoryEntry> fetchDb2BackupHistory(const ConnectionProfile &profile,
                                                     int limit,
                                                     const Cancellation &cancel,
                                                     QString *errorOut) {
    const QString sql = buildDb2BackupHistorySql(limit);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseDb2BackupHistory(res);
}

} // namespace quesail
