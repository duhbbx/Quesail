// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/snowflake_dba.hpp"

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

constexpr int kDefaultSnowflakeDbaMaxRows = 200;
constexpr qint64 kDefaultSnowflakeDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultSnowflakeDbaMaxCellBytes = 32768;
constexpr int kMaxIdentifierLen = 255;
constexpr qint64 kMaxTimeTravelOffsetSec = 90LL * 24LL * 3600LL; // 90 days max Enterprise

QueryLimits defaultSnowflakeDbaLimits() {
    return QueryLimits{kDefaultSnowflakeDbaMaxRows,
                       kDefaultSnowflakeDbaMaxBytes,
                       kDefaultSnowflakeDbaMaxCellBytes};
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

void ensureSingleLine(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

int clampInt(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QString normalizeObjectType(const QString &objectType) {
    const QString upper = objectType.trimmed().toUpper();
    if (upper == QLatin1String("TABLE") ||
        upper == QLatin1String("SCHEMA") ||
        upper == QLatin1String("DATABASE")) {
        return upper;
    }
    throw std::runtime_error(
        trText(QStringLiteral("不支持的 Snowflake 对象类型：%1")).arg(objectType).toStdString());
}

QString buildSchemaScopeClause(const QString &database, const QString &schema) {
    const QString db = database.trimmed();
    const QString sc = schema.trimmed();
    if (db.isEmpty() && sc.isEmpty())
        return {};
    if (!db.isEmpty() && sc.isEmpty()) {
        return QStringLiteral(" IN DATABASE %1")
            .arg(quoteSnowflakeDbaIdentifier(db, trText(QStringLiteral("数据库名"))));
    }
    if (db.isEmpty()) {
        return QStringLiteral(" IN SCHEMA %1")
            .arg(quoteSnowflakeDbaIdentifier(sc, trText(QStringLiteral("Schema 名"))));
    }
    return QStringLiteral(" IN SCHEMA %1.%2")
        .arg(quoteSnowflakeDbaIdentifier(db, trText(QStringLiteral("数据库名"))),
             quoteSnowflakeDbaIdentifier(sc, trText(QStringLiteral("Schema 名"))));
}

QString buildTypedObjectTarget(const QString &upperType,
                               const QString &database,
                               const QString &schema,
                               const QString &objectName,
                               const QString &labelPrefix) {
    const QString db = database.trimmed();
    const QString sc = schema.trimmed();
    const QString name = objectName.trimmed();
    if (upperType == QLatin1String("DATABASE")) {
        return quoteSnowflakeDbaIdentifier(
            name, labelPrefix.isEmpty() ? trText(QStringLiteral("数据库名")) : labelPrefix);
    }
    if (upperType == QLatin1String("SCHEMA")) {
        const QString scLabel = labelPrefix.isEmpty() ? trText(QStringLiteral("Schema 名")) : labelPrefix;
        if (db.isEmpty())
            return quoteSnowflakeDbaIdentifier(name, scLabel);
        return QStringLiteral("%1.%2")
            .arg(quoteSnowflakeDbaIdentifier(db, trText(QStringLiteral("数据库名"))),
                 quoteSnowflakeDbaIdentifier(name, scLabel));
    }
    return quoteSnowflakeDbaQualifiedName(
        db, sc, name, labelPrefix.isEmpty() ? trText(QStringLiteral("表名")) : labelPrefix);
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
           s == QLatin1String("1") || s == QLatin1String("on") ||
           s == QLatin1String("y");
}

QueryResult runBoundedSnowflakeQuery(const ConnectionProfile &profile,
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
            err.error = trText(QStringLiteral("无法创建 Snowflake 数据库会话"));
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
        err.error = trText(QStringLiteral("执行 Snowflake DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Identifier, Literal & Parameter Validation / Quoting
// ---------------------------------------------------------------------------

QString quoteSnowflakeDbaIdentifier(const QString &identifier, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = identifier.trimmed();
    ensureSingleLine(trimmed, fieldLabel, true);
    if (int(trimmed.size()) > kMaxIdentifierLen) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过 Snowflake 上限 (%2)"))
                .arg(fieldLabel)
                .arg(kMaxIdentifierLen)
                .toStdString());
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString quoteSnowflakeDbaQualifiedName(const QString &database,
                                       const QString &schema,
                                       const QString &objectName,
                                       const QString &objectLabel) {
    const QString db = database.trimmed();
    const QString sc = schema.trimmed();
    const QString obj = objectName.trimmed();
    if (!db.isEmpty() && sc.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("指定数据库时必须同时指定 Schema 名")).toStdString());
    }
    const QString objQuoted = quoteSnowflakeDbaIdentifier(
        obj, objectLabel.isEmpty() ? trText(QStringLiteral("对象名")) : objectLabel);
    if (sc.isEmpty())
        return objQuoted;
    const QString scQuoted = quoteSnowflakeDbaIdentifier(sc, trText(QStringLiteral("Schema 名")));
    if (db.isEmpty())
        return QStringLiteral("%1.%2").arg(scQuoted, objQuoted);
    const QString dbQuoted = quoteSnowflakeDbaIdentifier(db, trText(QStringLiteral("数据库名")));
    return QStringLiteral("%1.%2.%3").arg(dbQuoted, scQuoted, objQuoted);
}

QString quoteSnowflakeDbaLiteral(const QString &value, const QString &label, bool allowNewlines) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("字符串参数")) : label;
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(fieldLabel).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString quoteSnowflakeDbaQueryId(const QString &queryId) {
    const QString trimmed = queryId.trimmed();
    ensureSingleLine(trimmed, trText(QStringLiteral("Query ID")), true);
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9_-]{0,127}$"));
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("Query ID 格式无效，仅允许字母、数字、下划线和连字符"))
                .toStdString());
    }
    return quoteSnowflakeDbaLiteral(trimmed, trText(QStringLiteral("Query ID")));
}

QString quoteSnowflakeDbaWarehouseSize(const QString &size) {
    const QString trimmed = size.trimmed().toUpper();
    ensureSingleLine(trimmed, trText(QStringLiteral("Warehouse 规格")), true);
    static const QStringList kAllowed = QStringList{
        QStringLiteral("XSMALL"), QStringLiteral("X-SMALL"),
        QStringLiteral("SMALL"),
        QStringLiteral("MEDIUM"),
        QStringLiteral("LARGE"),
        QStringLiteral("XLARGE"), QStringLiteral("X-LARGE"),
        QStringLiteral("2XLARGE"), QStringLiteral("2X-LARGE"),
        QStringLiteral("3XLARGE"), QStringLiteral("3X-LARGE"),
        QStringLiteral("4XLARGE"), QStringLiteral("4X-LARGE"),
        QStringLiteral("5XLARGE"), QStringLiteral("5X-LARGE"),
        QStringLiteral("6XLARGE"), QStringLiteral("6X-LARGE")
    };
    if (!kAllowed.contains(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 Warehouse 规格：%1")).arg(size).toStdString());
    }
    return quoteSnowflakeDbaLiteral(trimmed, trText(QStringLiteral("Warehouse 规格")));
}

// ---------------------------------------------------------------------------
// 1. Warehouse & Compute Metering
// ---------------------------------------------------------------------------

QString buildSnowflakeDbaShowWarehousesSql(const QString &likePattern) {
    const QString trimmed = likePattern.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("SHOW WAREHOUSES;");
    return QStringLiteral("SHOW WAREHOUSES LIKE %1;")
        .arg(quoteSnowflakeDbaLiteral(trimmed, trText(QStringLiteral("Warehouse 过滤模式"))));
}

QVector<SnowflakeDbaWarehouseInfo> parseSnowflakeDbaWarehouses(const QueryResult &result) {
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iSize = findColumnIndex(result, QStringList{QStringLiteral("size")});
    const int iMinCluster = findColumnIndex(result, QStringList{QStringLiteral("min_cluster_count")});
    const int iMaxCluster = findColumnIndex(result, QStringList{QStringLiteral("max_cluster_count")});
    const int iStarted = findColumnIndex(result, QStringList{QStringLiteral("started_clusters")});
    const int iRunning = findColumnIndex(result, QStringList{QStringLiteral("running")});
    const int iQueued = findColumnIndex(result, QStringList{QStringLiteral("queued")});
    const int iDefault = findColumnIndex(result, QStringList{QStringLiteral("is_default")});
    const int iCurrent = findColumnIndex(result, QStringList{QStringLiteral("is_current")});
    const int iAutoSuspend = findColumnIndex(result, QStringList{QStringLiteral("auto_suspend")});
    const int iAutoResume = findColumnIndex(result, QStringList{QStringLiteral("auto_resume")});
    const int iAvailable = findColumnIndex(result, QStringList{QStringLiteral("available")});
    const int iProvisioning = findColumnIndex(result, QStringList{QStringLiteral("provisioning")});
    const int iQuiescing = findColumnIndex(result, QStringList{QStringLiteral("quiescing")});
    const int iOwner = findColumnIndex(result, QStringList{QStringLiteral("owner")});
    const int iComment = findColumnIndex(result, QStringList{QStringLiteral("comment")});

    QVector<SnowflakeDbaWarehouseInfo> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SnowflakeDbaWarehouseInfo info;
        info.name = stringCell(row, iName);
        info.state = stringCell(row, iState);
        info.type = stringCell(row, iType);
        info.size = stringCell(row, iSize);
        info.minClusterCount = intCell(row, iMinCluster);
        info.maxClusterCount = intCell(row, iMaxCluster);
        info.startedClusters = intCell(row, iStarted);
        info.running = intCell(row, iRunning);
        info.queued = intCell(row, iQueued);
        info.isDefault = boolCell(row, iDefault);
        info.isCurrent = boolCell(row, iCurrent);
        info.autoSuspend = int64Cell(row, iAutoSuspend);
        info.autoResume = boolCell(row, iAutoResume);
        info.available = doubleCell(row, iAvailable);
        info.provisioning = doubleCell(row, iProvisioning);
        info.quiescing = doubleCell(row, iQuiescing);
        info.owner = stringCell(row, iOwner);
        info.comment = stringCell(row, iComment);
        items.append(info);
    }
    return items;
}

QString buildSnowflakeDbaMeteringHistorySql(const QString &warehouseName,
                                            int days,
                                            int limit) {
    const int boundedDays = clampInt(days, 1, 365);
    const int boundedLimit = clampInt(limit, 1, 500);
    const QString wh = warehouseName.trimmed();
    QString sql = QStringLiteral(
        "SELECT START_TIME, END_TIME, WAREHOUSE_NAME, CREDITS_USED, "
        "CREDITS_USED_COMPUTE, CREDITS_USED_CLOUD_SERVICES "
        "FROM SNOWFLAKE.ACCOUNT_USAGE.WAREHOUSE_METERING_HISTORY "
        "WHERE START_TIME >= DATEADD(day, -%1, CURRENT_TIMESTAMP())")
        .arg(boundedDays);
    if (!wh.isEmpty()) {
        ensureSingleLine(wh, trText(QStringLiteral("Warehouse 名称")), false);
        sql += QStringLiteral(" AND WAREHOUSE_NAME = %1")
                   .arg(quoteSnowflakeDbaLiteral(wh, trText(QStringLiteral("Warehouse 名称"))));
    }
    sql += QStringLiteral(" ORDER BY START_TIME DESC LIMIT %1;").arg(boundedLimit);
    return sql;
}

QVector<SnowflakeDbaMeteringEntry> parseSnowflakeDbaMeteringHistory(const QueryResult &result) {
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("START_TIME")});
    const int iEnd = findColumnIndex(result, QStringList{QStringLiteral("END_TIME")});
    const int iWh = findColumnIndex(result, QStringList{QStringLiteral("WAREHOUSE_NAME")});
    const int iUsed = findColumnIndex(result, QStringList{QStringLiteral("CREDITS_USED")});
    const int iCompute = findColumnIndex(result, QStringList{QStringLiteral("CREDITS_USED_COMPUTE")});
    const int iCloud = findColumnIndex(result, QStringList{QStringLiteral("CREDITS_USED_CLOUD_SERVICES")});

    QVector<SnowflakeDbaMeteringEntry> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SnowflakeDbaMeteringEntry entry;
        entry.startTime = stringCell(row, iStart);
        entry.endTime = stringCell(row, iEnd);
        entry.warehouseName = stringCell(row, iWh);
        entry.creditsUsed = doubleCell(row, iUsed);
        entry.creditsUsedCompute = doubleCell(row, iCompute);
        entry.creditsUsedCloudServices = doubleCell(row, iCloud);
        items.append(entry);
    }
    return items;
}

QString buildSnowflakeDbaAlterWarehouseSql(const QString &warehouseName,
                                           const QString &action,
                                           const QString &warehouseSize,
                                           bool ifExists) {
    const QString whQuoted = quoteSnowflakeDbaIdentifier(
        warehouseName, trText(QStringLiteral("Warehouse 名称")));
    const QString prefix = ifExists
        ? QStringLiteral("ALTER WAREHOUSE IF EXISTS %1").arg(whQuoted)
        : QStringLiteral("ALTER WAREHOUSE %1").arg(whQuoted);
    const QString upperAction = action.trimmed().toUpper();
    if (upperAction == QLatin1String("SUSPEND"))
        return prefix + QStringLiteral(" SUSPEND;");
    if (upperAction == QLatin1String("RESUME"))
        return prefix + QStringLiteral(" RESUME;");
    if (upperAction == QLatin1String("SET_SIZE") || upperAction == QLatin1String("RESIZE")) {
        return QStringLiteral("%1 SET WAREHOUSE_SIZE = %2;")
            .arg(prefix, quoteSnowflakeDbaWarehouseSize(warehouseSize));
    }
    throw std::runtime_error(
        trText(QStringLiteral("不支持的 Warehouse 操作：%1")).arg(action).toStdString());
}

// ---------------------------------------------------------------------------
// 2. Query History & Slow SQL
// ---------------------------------------------------------------------------

QString buildSnowflakeDbaQueryHistorySql(const QString &warehouseName,
                                         const QString &userName,
                                         double minElapsedMs,
                                         int hoursBack,
                                         int limit) {
    if (!std::isfinite(minElapsedMs) || minElapsedMs < 0.0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小耗时必须为非负有限数值")).toStdString());
    }
    const int boundedHours = clampInt(hoursBack, 1, 168);
    const int boundedLimit = clampInt(limit, 1, 500);
    const int resultLimit = clampInt(std::max(boundedLimit, 500), 1, 10000);

    QStringList whereClauses;
    const QString wh = warehouseName.trimmed();
    if (!wh.isEmpty()) {
        ensureSingleLine(wh, trText(QStringLiteral("Warehouse 名称")), false);
        whereClauses.append(
            QStringLiteral("WAREHOUSE_NAME = %1")
                .arg(quoteSnowflakeDbaLiteral(wh, trText(QStringLiteral("Warehouse 名称")))));
    }
    const QString usr = userName.trimmed();
    if (!usr.isEmpty()) {
        ensureSingleLine(usr, trText(QStringLiteral("用户名")), false);
        whereClauses.append(
            QStringLiteral("USER_NAME = %1")
                .arg(quoteSnowflakeDbaLiteral(usr, trText(QStringLiteral("用户名")))));
    }
    if (minElapsedMs > 0.0) {
        whereClauses.append(
            QStringLiteral("TOTAL_ELAPSED_TIME >= %1")
                .arg(QString::number(minElapsedMs, 'f', 0)));
    }

    QString sql = QStringLiteral(
        "SELECT QUERY_ID, QUERY_TEXT, DATABASE_NAME, SCHEMA_NAME, "
        "WAREHOUSE_NAME, WAREHOUSE_SIZE, USER_NAME, ROLE_NAME, "
        "EXECUTION_STATUS, ERROR_CODE, ERROR_MESSAGE, "
        "START_TIME, END_TIME, TOTAL_ELAPSED_TIME, "
        "BYTES_SCANNED, ROWS_PRODUCED, CREDITS_USED_CLOUD_SERVICES "
        "FROM TABLE(INFORMATION_SCHEMA.QUERY_HISTORY("
        "END_TIME_RANGE_START => DATEADD(hour, -%1, CURRENT_TIMESTAMP()), "
        "RESULT_LIMIT => %2))")
        .arg(boundedHours)
        .arg(resultLimit);
    if (!whereClauses.isEmpty()) {
        sql += QStringLiteral(" WHERE ") + whereClauses.join(QStringLiteral(" AND "));
    }
    sql += QStringLiteral(" ORDER BY TOTAL_ELAPSED_TIME DESC LIMIT %1;").arg(boundedLimit);
    return sql;
}

QVector<SnowflakeDbaQueryHistoryEntry> parseSnowflakeDbaQueryHistory(const QueryResult &result) {
    const int iQueryId = findColumnIndex(result, QStringList{QStringLiteral("QUERY_ID")});
    const int iQueryText = findColumnIndex(result, QStringList{QStringLiteral("QUERY_TEXT")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("DATABASE_NAME")});
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("SCHEMA_NAME")});
    const int iWh = findColumnIndex(result, QStringList{QStringLiteral("WAREHOUSE_NAME")});
    const int iWhSize = findColumnIndex(result, QStringList{QStringLiteral("WAREHOUSE_SIZE")});
    const int iUser = findColumnIndex(result, QStringList{QStringLiteral("USER_NAME")});
    const int iRole = findColumnIndex(result, QStringList{QStringLiteral("ROLE_NAME")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("EXECUTION_STATUS")});
    const int iErrCode = findColumnIndex(result, QStringList{QStringLiteral("ERROR_CODE")});
    const int iErrMsg = findColumnIndex(result, QStringList{QStringLiteral("ERROR_MESSAGE")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("START_TIME")});
    const int iEnd = findColumnIndex(result, QStringList{QStringLiteral("END_TIME")});
    const int iElapsed = findColumnIndex(result, QStringList{QStringLiteral("TOTAL_ELAPSED_TIME")});
    const int iBytes = findColumnIndex(result, QStringList{QStringLiteral("BYTES_SCANNED")});
    const int iRows = findColumnIndex(result, QStringList{QStringLiteral("ROWS_PRODUCED")});
    const int iCredits = findColumnIndex(result, QStringList{QStringLiteral("CREDITS_USED_CLOUD_SERVICES")});

    QVector<SnowflakeDbaQueryHistoryEntry> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SnowflakeDbaQueryHistoryEntry entry;
        entry.queryId = stringCell(row, iQueryId);
        entry.queryText = stringCell(row, iQueryText);
        entry.databaseName = stringCell(row, iDb);
        entry.schemaName = stringCell(row, iSchema);
        entry.warehouseName = stringCell(row, iWh);
        entry.warehouseSize = stringCell(row, iWhSize);
        entry.userName = stringCell(row, iUser);
        entry.roleName = stringCell(row, iRole);
        entry.executionStatus = stringCell(row, iStatus);
        entry.errorCode = stringCell(row, iErrCode);
        entry.errorMessage = stringCell(row, iErrMsg);
        entry.startTime = stringCell(row, iStart);
        entry.endTime = stringCell(row, iEnd);
        entry.totalElapsedMs = int64Cell(row, iElapsed);
        entry.bytesScanned = int64Cell(row, iBytes);
        entry.rowsProduced = int64Cell(row, iRows);
        entry.creditsUsedCloudServices = doubleCell(row, iCredits);
        items.append(entry);
    }
    return items;
}

QString buildSnowflakeDbaCancelQuerySql(const QString &queryId) {
    return QStringLiteral("SELECT SYSTEM$CANCEL_QUERY(%1);")
        .arg(quoteSnowflakeDbaQueryId(queryId));
}

// ---------------------------------------------------------------------------
// 3. Time Travel, Undrop & Zero-Copy Clone
// ---------------------------------------------------------------------------

QString buildSnowflakeDbaTimeTravelClause(const QString &mode, const QString &value) {
    const QString upperMode = mode.trimmed().toUpper();
    if (upperMode.isEmpty() || upperMode == QLatin1String("NONE"))
        return {};
    if (upperMode == QLatin1String("OFFSET")) {
        const QString trimmed = value.trimmed();
        ensureSingleLine(trimmed, trText(QStringLiteral("Time Travel OFFSET")), true);
        bool ok = false;
        const qint64 offsetSec = trimmed.toLongLong(&ok);
        if (!ok || offsetSec > 0 || offsetSec < -kMaxTimeTravelOffsetSec) {
            throw std::runtime_error(
                trText(QStringLiteral("OFFSET 必须为 -%1 至 0 之间的整数秒"))
                    .arg(kMaxTimeTravelOffsetSec)
                    .toStdString());
        }
        return QStringLiteral("AT(OFFSET => %1)").arg(offsetSec);
    }
    if (upperMode == QLatin1String("TIMESTAMP")) {
        const QString trimmed = value.trimmed();
        ensureSingleLine(trimmed, trText(QStringLiteral("Time Travel 时间戳")), true);
        static const QRegularExpression tsRe(
            QStringLiteral("^[0-9]{4}-[0-9]{2}-[0-9]{2}(?:[ T][0-9]{2}:[0-9]{2}(?::[0-9]{2}(?:\\.[0-9]{1,9})?)?(?:Z|[+-][0-9]{2}:?[0-9]{2})?)?$"));
        if (!tsRe.match(trimmed).hasMatch()) {
            throw std::runtime_error(
                trText(QStringLiteral("时间戳格式无效，示例：2026-01-15 10:30:00"))
                    .toStdString());
        }
        return QStringLiteral("AT(TIMESTAMP => %1::TIMESTAMP_LTZ)")
            .arg(quoteSnowflakeDbaLiteral(trimmed, trText(QStringLiteral("Time Travel 时间戳"))));
    }
    if (upperMode == QLatin1String("STATEMENT")) {
        return QStringLiteral("BEFORE(STATEMENT => %1)")
            .arg(quoteSnowflakeDbaQueryId(value));
    }
    throw std::runtime_error(
        trText(QStringLiteral("不支持的 Time Travel 模式：%1")).arg(mode).toStdString());
}

QString buildSnowflakeDbaTimeTravelSelectSql(const QString &database,
                                             const QString &schema,
                                             const QString &tableName,
                                             const QString &mode,
                                             const QString &value,
                                             int limit) {
    const QString upperMode = mode.trimmed().toUpper();
    if (upperMode.isEmpty() || upperMode == QLatin1String("NONE")) {
        throw std::runtime_error(
            trText(QStringLiteral("请指定 Time Travel 模式（OFFSET / TIMESTAMP / STATEMENT）"))
                .toStdString());
    }
    const QString qualified = quoteSnowflakeDbaQualifiedName(
        database, schema, tableName, trText(QStringLiteral("表名")));
    const QString clause = buildSnowflakeDbaTimeTravelClause(upperMode, value);
    const int boundedLimit = clampInt(limit, 1, 500);
    return QStringLiteral("SELECT * FROM %1 %2 LIMIT %3;")
        .arg(qualified, clause)
        .arg(boundedLimit);
}

QString buildSnowflakeDbaUndropSql(const QString &objectType,
                                   const QString &database,
                                   const QString &schema,
                                   const QString &objectName) {
    const QString upperType = normalizeObjectType(objectType);
    const QString target = buildTypedObjectTarget(
        upperType, database, schema, objectName, {});
    return QStringLiteral("UNDROP %1 %2;").arg(upperType, target);
}

QString buildSnowflakeDbaCloneSql(const QString &objectType,
                                  const QString &targetDatabase,
                                  const QString &targetSchema,
                                  const QString &targetName,
                                  const QString &sourceDatabase,
                                  const QString &sourceSchema,
                                  const QString &sourceName,
                                  const QString &timeTravelMode,
                                  const QString &timeTravelValue) {
    const QString upperType = normalizeObjectType(objectType);
    const QString target = buildTypedObjectTarget(
        upperType, targetDatabase, targetSchema, targetName, trText(QStringLiteral("目标对象名")));
    const QString source = buildTypedObjectTarget(
        upperType, sourceDatabase, sourceSchema, sourceName, trText(QStringLiteral("源对象名")));
    const QString ttClause = buildSnowflakeDbaTimeTravelClause(timeTravelMode, timeTravelValue);
    if (ttClause.isEmpty()) {
        return QStringLiteral("CREATE %1 %2 CLONE %3;")
            .arg(upperType, target, source);
    }
    return QStringLiteral("CREATE %1 %2 CLONE %3 %4;")
        .arg(upperType, target, source, ttClause);
}

// ---------------------------------------------------------------------------
// 4. Stage / Snowpipe / Task
// ---------------------------------------------------------------------------

QString buildSnowflakeDbaShowStagesSql(const QString &database, const QString &schema) {
    const QString scope = buildSchemaScopeClause(database, schema);
    return QStringLiteral("SHOW STAGES%1;").arg(scope);
}

QVector<SnowflakeDbaStageInfo> parseSnowflakeDbaStages(const QueryResult &result) {
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("database_name")});
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int iUrl = findColumnIndex(result, QStringList{QStringLiteral("url")});
    const int iOwner = findColumnIndex(result, QStringList{QStringLiteral("owner")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iCloud = findColumnIndex(result, QStringList{QStringLiteral("cloud")});
    const int iRegion = findColumnIndex(result, QStringList{QStringLiteral("region")});
    const int iIntegration = findColumnIndex(result, QStringList{QStringLiteral("storage_integration")});
    const int iComment = findColumnIndex(result, QStringList{QStringLiteral("comment")});

    QVector<SnowflakeDbaStageInfo> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SnowflakeDbaStageInfo info;
        info.name = stringCell(row, iName);
        info.databaseName = stringCell(row, iDb);
        info.schemaName = stringCell(row, iSchema);
        info.url = stringCell(row, iUrl);
        info.owner = stringCell(row, iOwner);
        info.type = stringCell(row, iType);
        info.cloud = stringCell(row, iCloud);
        info.region = stringCell(row, iRegion);
        info.storageIntegration = stringCell(row, iIntegration);
        info.comment = stringCell(row, iComment);
        items.append(info);
    }
    return items;
}

QString buildSnowflakeDbaShowPipesSql(const QString &database, const QString &schema) {
    const QString scope = buildSchemaScopeClause(database, schema);
    return QStringLiteral("SHOW PIPES%1;").arg(scope);
}

QVector<SnowflakeDbaPipeInfo> parseSnowflakeDbaPipes(const QueryResult &result) {
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("database_name")});
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int iOwner = findColumnIndex(result, QStringList{QStringLiteral("owner")});
    const int iDef = findColumnIndex(result, QStringList{QStringLiteral("definition")});
    const int iNotif = findColumnIndex(result, QStringList{QStringLiteral("notification_channel")});
    const int iComment = findColumnIndex(result, QStringList{QStringLiteral("comment")});
    const int iCreated = findColumnIndex(result, QStringList{QStringLiteral("created_on")});

    QVector<SnowflakeDbaPipeInfo> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SnowflakeDbaPipeInfo info;
        info.name = stringCell(row, iName);
        info.databaseName = stringCell(row, iDb);
        info.schemaName = stringCell(row, iSchema);
        info.owner = stringCell(row, iOwner);
        info.definition = stringCell(row, iDef);
        info.notificationChannel = stringCell(row, iNotif);
        info.comment = stringCell(row, iComment);
        info.createdOn = stringCell(row, iCreated);
        items.append(info);
    }
    return items;
}

QString buildSnowflakeDbaShowTasksSql(const QString &database, const QString &schema) {
    const QString scope = buildSchemaScopeClause(database, schema);
    return QStringLiteral("SHOW TASKS%1;").arg(scope);
}

QVector<SnowflakeDbaTaskInfo> parseSnowflakeDbaTasks(const QueryResult &result) {
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("database_name")});
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int iOwner = findColumnIndex(result, QStringList{QStringLiteral("owner")});
    const int iWh = findColumnIndex(result, QStringList{QStringLiteral("warehouse")});
    const int iSchedule = findColumnIndex(result, QStringList{QStringLiteral("schedule")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iPred = findColumnIndex(result, QStringList{QStringLiteral("predecessors")});
    const int iDef = findColumnIndex(result, QStringList{QStringLiteral("definition")});
    const int iComment = findColumnIndex(result, QStringList{QStringLiteral("comment")});
    const int iCreated = findColumnIndex(result, QStringList{QStringLiteral("created_on")});

    QVector<SnowflakeDbaTaskInfo> items;
    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SnowflakeDbaTaskInfo info;
        info.name = stringCell(row, iName);
        info.databaseName = stringCell(row, iDb);
        info.schemaName = stringCell(row, iSchema);
        info.owner = stringCell(row, iOwner);
        info.warehouse = stringCell(row, iWh);
        info.schedule = stringCell(row, iSchedule);
        info.state = stringCell(row, iState);
        info.predecessors = stringCell(row, iPred);
        info.definition = stringCell(row, iDef);
        info.comment = stringCell(row, iComment);
        info.createdOn = stringCell(row, iCreated);
        items.append(info);
    }
    return items;
}

QString buildSnowflakeDbaAlterTaskSql(const QString &database,
                                      const QString &schema,
                                      const QString &taskName,
                                      const QString &action) {
    const QString upperAction = action.trimmed().toUpper();
    if (upperAction != QLatin1String("RESUME") && upperAction != QLatin1String("SUSPEND")) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 Task 操作：%1（仅允许 RESUME / SUSPEND）"))
                .arg(action)
                .toStdString());
    }
    const QString target = quoteSnowflakeDbaQualifiedName(
        database, schema, taskName, trText(QStringLiteral("Task 名称")));
    return QStringLiteral("ALTER TASK %1 %2;").arg(target, upperAction);
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeSnowflakeDbaSql(const ConnectionProfile &profile,
                                   const QString &sql,
                                   const Cancellation &cancel,
                                   QueryLimits limits) {
    return runBoundedSnowflakeQuery(profile, sql, cancel, limits, nullptr);
}

QVector<SnowflakeDbaWarehouseInfo> fetchSnowflakeDbaWarehouses(
    const ConnectionProfile &profile,
    const QString &likePattern,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedSnowflakeQuery(
        profile, buildSnowflakeDbaShowWarehousesSql(likePattern),
        cancel, defaultSnowflakeDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseSnowflakeDbaWarehouses(res);
}

QVector<SnowflakeDbaMeteringEntry> fetchSnowflakeDbaMeteringHistory(
    const ConnectionProfile &profile,
    const QString &warehouseName,
    int days,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const int boundedLimit = clampInt(limit, 1, 500);
    const QueryLimits limits{std::max(kDefaultSnowflakeDbaMaxRows, boundedLimit),
                             kDefaultSnowflakeDbaMaxBytes,
                             kDefaultSnowflakeDbaMaxCellBytes};
    const QueryResult res = runBoundedSnowflakeQuery(
        profile, buildSnowflakeDbaMeteringHistorySql(warehouseName, days, boundedLimit),
        cancel, limits, errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseSnowflakeDbaMeteringHistory(res);
}

QVector<SnowflakeDbaQueryHistoryEntry> fetchSnowflakeDbaQueryHistory(
    const ConnectionProfile &profile,
    const QString &warehouseName,
    const QString &userName,
    double minElapsedMs,
    int hoursBack,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const int boundedLimit = clampInt(limit, 1, 500);
    const QueryLimits limits{std::max(kDefaultSnowflakeDbaMaxRows, boundedLimit),
                             kDefaultSnowflakeDbaMaxBytes,
                             kDefaultSnowflakeDbaMaxCellBytes};
    const QueryResult res = runBoundedSnowflakeQuery(
        profile, buildSnowflakeDbaQueryHistorySql(warehouseName, userName, minElapsedMs, hoursBack, boundedLimit),
        cancel, limits, errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseSnowflakeDbaQueryHistory(res);
}

QVector<SnowflakeDbaStageInfo> fetchSnowflakeDbaStages(
    const ConnectionProfile &profile,
    const QString &database,
    const QString &schema,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedSnowflakeQuery(
        profile, buildSnowflakeDbaShowStagesSql(database, schema),
        cancel, defaultSnowflakeDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseSnowflakeDbaStages(res);
}

QVector<SnowflakeDbaPipeInfo> fetchSnowflakeDbaPipes(
    const ConnectionProfile &profile,
    const QString &database,
    const QString &schema,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedSnowflakeQuery(
        profile, buildSnowflakeDbaShowPipesSql(database, schema),
        cancel, defaultSnowflakeDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseSnowflakeDbaPipes(res);
}

QVector<SnowflakeDbaTaskInfo> fetchSnowflakeDbaTasks(
    const ConnectionProfile &profile,
    const QString &database,
    const QString &schema,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedSnowflakeQuery(
        profile, buildSnowflakeDbaShowTasksSql(database, schema),
        cancel, defaultSnowflakeDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseSnowflakeDbaTasks(res);
}

} // namespace quesail
