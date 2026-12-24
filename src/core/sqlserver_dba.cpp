// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sqlserver_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QSet>
#include <QStringList>
#include <QVariant>
#include <QXmlStreamReader>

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

void ensureValidSingleLine(const QString &value, const QString &label, bool required = true) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

QString quoteBracketIdent(const QString &raw, const QString &label) {
    ensureValidSingleLine(raw, label, true);
    QString trimmed = raw.trimmed();
    trimmed.replace(QLatin1Char(']'), QStringLiteral("]]"));
    return QLatin1Char('[') + trimmed + QLatin1Char(']');
}

QString quoteNString(const QString &value, const QString &label, bool allowNewlines = false) {
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("N'") + escaped + QLatin1Char('\'');
}

QString quoteRequiredPath(const QString &path, const QString &label) {
    ensureValidSingleLine(path, label, true);
    return quoteNString(path.trimmed(), label, false);
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (const QString &candidate : candidates) {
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
            err.error = trText(QStringLiteral("无法创建 SQL Server 数据库会话"));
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
        err.error = trText(QStringLiteral("执行 SQL Server DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

QString recommendActionForFrag(double fragPercent) {
    if (fragPercent >= 30.0)
        return QStringLiteral("REBUILD");
    if (fragPercent >= 5.0)
        return QStringLiteral("REORGANIZE");
    return QStringLiteral("NONE");
}

QString collectChildIdModeList(QXmlStreamReader &reader, const QString &itemTag) {
    QStringList parts;
    const int targetDepth = 1;
    int depth = targetDepth;
    while (!reader.atEnd() && depth > 0) {
        const auto token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            ++depth;
            if (reader.name().toString().compare(itemTag, Qt::CaseInsensitive) == 0) {
                const QString id = reader.attributes().value(QLatin1String("id")).toString().trimmed();
                const QString mode = reader.attributes().value(QLatin1String("mode")).toString().trimmed();
                if (!id.isEmpty()) {
                    parts.append(mode.isEmpty() ? id : QStringLiteral("%1(%2)").arg(id, mode));
                }
            }
        } else if (token == QXmlStreamReader::EndElement) {
            --depth;
        }
    }
    return parts.join(QStringLiteral(", "));
}

} // namespace

// ---------------------------------------------------------------------------
// 1. .bak Backup & Restore
// ---------------------------------------------------------------------------

QString buildSqlServerBackupSql(const SqlServerBackupOptions &opt) {
    const QString dbIdent = quoteBracketIdent(opt.database, trText(QStringLiteral("数据库名称")));
    const QString pathLit = quoteRequiredPath(opt.backupPath, trText(QStringLiteral("备份文件路径")));
    if (opt.statsPercent < 0 || opt.statsPercent > 100) {
        throw std::runtime_error(
            trText(QStringLiteral("STATS 百分比必须在 0 到 100 之间")).toStdString());
    }

    QStringList withOptions;
    QString keyword = QStringLiteral("BACKUP DATABASE");
    switch (opt.type) {
    case SqlServerBackupType::Full:
        break;
    case SqlServerBackupType::Differential:
        withOptions.append(QStringLiteral("DIFFERENTIAL"));
        break;
    case SqlServerBackupType::TransactionLog:
        keyword = QStringLiteral("BACKUP LOG");
        break;
    }

    if (opt.copyOnly)
        withOptions.append(QStringLiteral("COPY_ONLY"));
    withOptions.append(opt.init ? QStringLiteral("INIT") : QStringLiteral("NOINIT"));
    if (opt.compression)
        withOptions.append(QStringLiteral("COMPRESSION"));
    if (opt.checksum)
        withOptions.append(QStringLiteral("CHECKSUM"));
    if (opt.statsPercent > 0)
        withOptions.append(QStringLiteral("STATS = %1").arg(opt.statsPercent));
    if (!opt.description.trimmed().isEmpty()) {
        withOptions.append(QStringLiteral("DESCRIPTION = %1")
                               .arg(quoteNString(opt.description.trimmed(),
                                                 trText(QStringLiteral("备份描述")),
                                                 true)));
    }

    return QStringLiteral("%1 %2\nTO DISK = %3\nWITH %4;")
        .arg(keyword, dbIdent, pathLit, withOptions.join(QStringLiteral(", ")));
}

QString buildSqlServerRestoreHeaderOnlySql(const QString &backupPath) {
    const QString pathLit = quoteRequiredPath(backupPath, trText(QStringLiteral("备份文件路径")));
    return QStringLiteral("RESTORE HEADERONLY FROM DISK = %1;").arg(pathLit);
}

QString buildSqlServerRestoreFileListOnlySql(const QString &backupPath) {
    const QString pathLit = quoteRequiredPath(backupPath, trText(QStringLiteral("备份文件路径")));
    return QStringLiteral("RESTORE FILELISTONLY FROM DISK = %1;").arg(pathLit);
}

QVector<SqlServerBackupFileInfo> parseSqlServerBackupFileList(const QueryResult &result) {
    QVector<SqlServerBackupFileInfo> out;
    const int idxLogical = findColumnIndex(result, QStringList{QStringLiteral("LogicalName")});
    const int idxPhysical = findColumnIndex(result, QStringList{QStringLiteral("PhysicalName")});
    const int idxType = findColumnIndex(result, QStringList{QStringLiteral("Type")});
    const int idxFg = findColumnIndex(result, QStringList{QStringLiteral("FileGroupName")});
    const int idxSize = findColumnIndex(result, QStringList{QStringLiteral("Size")});
    const int idxMaxSize = findColumnIndex(result, QStringList{QStringLiteral("MaxSize")});

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SqlServerBackupFileInfo info;
        info.logicalName = stringCell(row, idxLogical);
        info.physicalName = stringCell(row, idxPhysical);
        info.type = stringCell(row, idxType);
        info.fileGroupName = stringCell(row, idxFg);
        info.sizeBytes = int64Cell(row, idxSize);
        info.maxSizeBytes = int64Cell(row, idxMaxSize);
        if (!info.logicalName.isEmpty() || !info.physicalName.isEmpty())
            out.append(info);
    }
    return out;
}

QString buildSqlServerRestoreSql(const SqlServerRestoreOptions &opt) {
    const QString dbIdent = quoteBracketIdent(opt.database, trText(QStringLiteral("目标数据库名称")));
    const QString pathLit = quoteRequiredPath(opt.backupPath, trText(QStringLiteral("备份文件路径")));
    if (opt.statsPercent < 0 || opt.statsPercent > 100) {
        throw std::runtime_error(
            trText(QStringLiteral("STATS 百分比必须在 0 到 100 之间")).toStdString());
    }

    QStringList withOptions;
    for (int i = 0; i < int(opt.moves.size()); ++i) {
        const auto &m = opt.moves.at(i);
        const QString logical = m.logicalName.trimmed();
        const QString target = m.targetPhysicalPath.trimmed();
        if (logical.isEmpty() && target.isEmpty())
            continue;
        const QString logicalLit = quoteNString(logical, trText(QStringLiteral("逻辑文件名")));
        const QString targetLit = quoteRequiredPath(target, trText(QStringLiteral("目标物理路径")));
        withOptions.append(QStringLiteral("MOVE %1 TO %2").arg(logicalLit, targetLit));
    }
    if (opt.replace)
        withOptions.append(QStringLiteral("REPLACE"));
    withOptions.append(opt.recovery ? QStringLiteral("RECOVERY") : QStringLiteral("NORECOVERY"));
    if (opt.statsPercent > 0)
        withOptions.append(QStringLiteral("STATS = %1").arg(opt.statsPercent));

    QStringList statements;
    if (opt.singleUser) {
        statements.append(
            QStringLiteral("ALTER DATABASE %1 SET SINGLE_USER WITH ROLLBACK IMMEDIATE;").arg(dbIdent));
    }
    statements.append(QStringLiteral("RESTORE DATABASE %1\nFROM DISK = %2\nWITH %3;")
                          .arg(dbIdent, pathLit, withOptions.join(QStringLiteral(",\n     "))));
    if (opt.singleUser) {
        statements.append(QStringLiteral("ALTER DATABASE %1 SET MULTI_USER;").arg(dbIdent));
    }
    return statements.join(QStringLiteral("\n"));
}

// ---------------------------------------------------------------------------
// 2. Query Store Diagnostics
// ---------------------------------------------------------------------------

QString buildSqlServerQueryStoreStatusSql() {
    return QStringLiteral(
        "SELECT actual_state_desc, desired_state_desc, readonly_reason,\n"
        "       current_storage_size_mb, max_storage_size_mb,\n"
        "       stale_query_threshold_days, size_based_cleanup_mode_desc,\n"
        "       query_capture_mode_desc\n"
        "FROM sys.database_query_store_options;");
}

QString buildSqlServerQueryStoreTopSql(int limit, const QString &sortBy) {
    const int safeLimit = std::max(1, std::min(500, limit));
    const QString key = sortBy.trimmed().toLower();
    QString orderExpr = QStringLiteral("avg_duration_ms");
    if (key == QLatin1String("cpu")) {
        orderExpr = QStringLiteral("avg_cpu_ms");
    } else if (key == QLatin1String("reads") || key == QLatin1String("logical_reads")) {
        orderExpr = QStringLiteral("avg_logical_reads");
    } else if (key == QLatin1String("executions") || key == QLatin1String("count")) {
        orderExpr = QStringLiteral("count_executions");
    }

    return QStringLiteral(
               "SELECT TOP (%1)\n"
               "       q.query_id,\n"
               "       p.plan_id,\n"
               "       qt.query_sql_text AS sql_text,\n"
               "       SUM(rs.count_executions) AS count_executions,\n"
               "       CAST(AVG(rs.avg_duration) / 1000.0 AS FLOAT) AS avg_duration_ms,\n"
               "       CAST(AVG(rs.avg_cpu_time) / 1000.0 AS FLOAT) AS avg_cpu_ms,\n"
               "       CAST(AVG(rs.avg_logical_io_reads) AS FLOAT) AS avg_logical_reads,\n"
               "       CAST(MAX(CASE WHEN p.is_forced_plan = 1 THEN 1 ELSE 0 END) AS BIT) AS is_forced_plan,\n"
               "       CAST(CASE WHEN MAX(rs.max_duration) > AVG(rs.avg_duration) * 3.0\n"
               "                  AND SUM(rs.count_executions) >= 5 THEN 1 ELSE 0 END AS BIT) AS has_regression\n"
               "FROM sys.query_store_runtime_stats rs\n"
               "JOIN sys.query_store_plan p ON p.plan_id = rs.plan_id\n"
               "JOIN sys.query_store_query q ON q.query_id = p.query_id\n"
               "JOIN sys.query_store_query_text qt ON qt.query_text_id = q.query_text_id\n"
               "GROUP BY q.query_id, p.plan_id, qt.query_sql_text\n"
               "ORDER BY %2 DESC;")
        .arg(safeLimit)
        .arg(orderExpr);
}

QVector<SqlServerQueryStoreEntry> parseSqlServerQueryStoreRows(const QueryResult &result) {
    QVector<SqlServerQueryStoreEntry> out;
    const int idxQueryId = findColumnIndex(result, QStringList{QStringLiteral("query_id"), QStringLiteral("QueryId")});
    const int idxPlanId = findColumnIndex(result, QStringList{QStringLiteral("plan_id"), QStringLiteral("PlanId")});
    const int idxSql = findColumnIndex(result, QStringList{QStringLiteral("sql_text"), QStringLiteral("query_sql_text")});
    const int idxCount = findColumnIndex(result, QStringList{QStringLiteral("count_executions"), QStringLiteral("executions")});
    const int idxDur = findColumnIndex(result, QStringList{QStringLiteral("avg_duration_ms"), QStringLiteral("avg_duration")});
    const int idxCpu = findColumnIndex(result, QStringList{QStringLiteral("avg_cpu_ms"), QStringLiteral("avg_cpu_time")});
    const int idxReads = findColumnIndex(result, QStringList{QStringLiteral("avg_logical_reads"), QStringLiteral("avg_logical_io_reads")});
    const int idxForced = findColumnIndex(result, QStringList{QStringLiteral("is_forced_plan")});
    const int idxRegr = findColumnIndex(result, QStringList{QStringLiteral("has_regression")});

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SqlServerQueryStoreEntry entry;
        entry.queryId = int64Cell(row, idxQueryId);
        entry.planId = int64Cell(row, idxPlanId);
        entry.sqlText = stringCell(row, idxSql);
        entry.countExecutions = int64Cell(row, idxCount);
        entry.avgDurationMs = doubleCell(row, idxDur);
        entry.avgCpuMs = doubleCell(row, idxCpu);
        entry.avgLogicalReads = doubleCell(row, idxReads);
        entry.isForcedPlan = boolCell(row, idxForced);
        entry.hasRegression = boolCell(row, idxRegr);
        out.append(entry);
    }
    return out;
}

QString buildSqlServerForcePlanSql(qint64 queryId, qint64 planId, bool force) {
    if (queryId <= 0 || planId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("Query ID 与 Plan ID 必须为正整数")).toStdString());
    }
    const QString proc = force ? QStringLiteral("sp_query_store_force_plan")
                               : QStringLiteral("sp_query_store_unforce_plan");
    return QStringLiteral("EXEC %1 @query_id = %2, @plan_id = %3;")
        .arg(proc)
        .arg(queryId)
        .arg(planId);
}

// ---------------------------------------------------------------------------
// 3. Linked Servers & Extended Properties
// ---------------------------------------------------------------------------

QString buildSqlServerLinkedServersSql() {
    return QStringLiteral(
        "SELECT server_id, name, product, provider, data_source,\n"
        "       is_linked, is_rpc_out_enabled, is_data_access_enabled\n"
        "FROM sys.servers\n"
        "WHERE is_linked = 1\n"
        "ORDER BY name;");
}

QVector<SqlServerLinkedServerInfo> parseSqlServerLinkedServers(const QueryResult &result) {
    QVector<SqlServerLinkedServerInfo> out;
    const int idxId = findColumnIndex(result, QStringList{QStringLiteral("server_id")});
    const int idxName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int idxProduct = findColumnIndex(result, QStringList{QStringLiteral("product")});
    const int idxProvider = findColumnIndex(result, QStringList{QStringLiteral("provider")});
    const int idxDataSource = findColumnIndex(result, QStringList{QStringLiteral("data_source")});
    const int idxLinked = findColumnIndex(result, QStringList{QStringLiteral("is_linked")});
    const int idxRpcOut = findColumnIndex(result, QStringList{QStringLiteral("is_rpc_out_enabled")});
    const int idxDataAccess = findColumnIndex(result, QStringList{QStringLiteral("is_data_access_enabled")});

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SqlServerLinkedServerInfo info;
        info.serverId = intCell(row, idxId);
        info.name = stringCell(row, idxName);
        info.product = stringCell(row, idxProduct);
        info.provider = stringCell(row, idxProvider);
        info.dataSource = stringCell(row, idxDataSource);
        info.isLinked = boolCell(row, idxLinked);
        info.isRpcOutEnabled = boolCell(row, idxRpcOut);
        info.isDataAccessEnabled = boolCell(row, idxDataAccess);
        if (!info.name.isEmpty())
            out.append(info);
    }
    return out;
}

QString buildSqlServerCreateLinkedServerSql(const QString &name,
                                            const QString &product,
                                            const QString &provider,
                                            const QString &dataSource) {
    ensureValidSingleLine(name, trText(QStringLiteral("链接服务器名称")), true);
    ensureValidSingleLine(product, trText(QStringLiteral("产品名称")), false);
    ensureValidSingleLine(provider, trText(QStringLiteral("提供程序")), true);
    ensureValidSingleLine(dataSource, trText(QStringLiteral("数据源")), false);

    QStringList args;
    args.append(QStringLiteral("@server = %1")
                    .arg(quoteNString(name.trimmed(), trText(QStringLiteral("链接服务器名称")))));
    args.append(QStringLiteral("@srvproduct = %1")
                    .arg(quoteNString(product.trimmed(), trText(QStringLiteral("产品名称")))));
    args.append(QStringLiteral("@provider = %1")
                    .arg(quoteNString(provider.trimmed(), trText(QStringLiteral("提供程序")))));
    if (!dataSource.trimmed().isEmpty()) {
        args.append(QStringLiteral("@datasrc = %1")
                        .arg(quoteNString(dataSource.trimmed(), trText(QStringLiteral("数据源")))));
    }

    return trText(QStringLiteral("EXEC master.dbo.sp_addlinkedserver %1;\n"
                          "-- 请通过安全凭据管理配置 sp_addlinkedsrvlogin，切勿在脚本中明文保存密码"))
        .arg(args.join(QStringLiteral(", ")));
}

QString buildSqlServerDropLinkedServerSql(const QString &name, bool dropLogins) {
    ensureValidSingleLine(name, trText(QStringLiteral("链接服务器名称")), true);
    const QString serverLit =
        quoteNString(name.trimmed(), trText(QStringLiteral("链接服务器名称")));
    if (dropLogins) {
        return QStringLiteral("EXEC master.dbo.sp_dropserver @server = %1, @droplogins = 'droplogins';")
            .arg(serverLit);
    }
    return QStringLiteral("EXEC master.dbo.sp_dropserver @server = %1;").arg(serverLit);
}

QString buildSqlServerTestLinkedServerSql(const QString &name) {
    ensureValidSingleLine(name, trText(QStringLiteral("链接服务器名称")), true);
    return QStringLiteral("EXEC master.dbo.sp_testlinkedserver @servername = %1;")
        .arg(quoteNString(name.trimmed(), trText(QStringLiteral("链接服务器名称"))));
}

QString buildSqlServerExtendedPropertiesSql(const QString &schemaName,
                                            const QString &objectName) {
    ensureValidSingleLine(schemaName, trText(QStringLiteral("架构名称")), true);
    ensureValidSingleLine(objectName, trText(QStringLiteral("对象名称")), false);
    const QString schemaLit =
        quoteNString(schemaName.trimmed(), trText(QStringLiteral("架构名称")));
    QString whereExtra;
    if (!objectName.trimmed().isEmpty()) {
        const QString objLit =
            quoteNString(objectName.trimmed(), trText(QStringLiteral("对象名称")));
        whereExtra = QStringLiteral("  AND o.name = %1\n").arg(objLit);
    }
    return QStringLiteral(
               "SELECT s.name AS schema_name,\n"
               "       o.name AS object_name,\n"
               "       ISNULL(c.name, N'') AS column_name,\n"
               "       ep.name AS property_name,\n"
               "       CAST(ep.value AS NVARCHAR(MAX)) AS property_value\n"
               "FROM sys.extended_properties ep\n"
               "JOIN sys.objects o ON o.object_id = ep.major_id\n"
               "JOIN sys.schemas s ON s.schema_id = o.schema_id\n"
               "LEFT JOIN sys.columns c ON c.object_id = ep.major_id AND c.column_id = ep.minor_id\n"
               "WHERE ep.class = 1\n"
               "  AND s.name = %1\n"
               "%2"
               "ORDER BY s.name, o.name, c.column_id, ep.name;")
        .arg(schemaLit, whereExtra);
}

QVector<SqlServerExtendedProperty> parseSqlServerExtendedProperties(const QueryResult &result) {
    QVector<SqlServerExtendedProperty> out;
    const int idxSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int idxObject = findColumnIndex(result, QStringList{QStringLiteral("object_name"), QStringLiteral("table_name")});
    const int idxColumn = findColumnIndex(result, QStringList{QStringLiteral("column_name")});
    const int idxName = findColumnIndex(result, QStringList{QStringLiteral("property_name"), QStringLiteral("name")});
    const int idxVal = findColumnIndex(result, QStringList{QStringLiteral("property_value"), QStringLiteral("value")});

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SqlServerExtendedProperty prop;
        prop.schemaName = stringCell(row, idxSchema);
        prop.objectName = stringCell(row, idxObject);
        prop.columnName = stringCell(row, idxColumn);
        prop.propertyName = stringCell(row, idxName);
        prop.value = stringCell(row, idxVal);
        out.append(prop);
    }
    return out;
}

QString buildSqlServerUpsertExtendedPropertySql(const QString &schemaName,
                                                const QString &tableName,
                                                const QString &columnName,
                                                const QString &propertyName,
                                                const QString &value,
                                                bool exists) {
    ensureValidSingleLine(schemaName, trText(QStringLiteral("架构名称")), true);
    ensureValidSingleLine(tableName, trText(QStringLiteral("表名称")), true);
    ensureValidSingleLine(columnName, trText(QStringLiteral("列名称")), false);
    ensureValidSingleLine(propertyName, trText(QStringLiteral("扩展属性名称")), true);

    const QString proc = exists ? QStringLiteral("sys.sp_updateextendedproperty")
                                : QStringLiteral("sys.sp_addextendedproperty");
    QStringList args;
    args.append(QStringLiteral("@name = %1")
                    .arg(quoteNString(propertyName.trimmed(), trText(QStringLiteral("扩展属性名称")))));
    args.append(QStringLiteral("@value = %1")
                    .arg(quoteNString(value, trText(QStringLiteral("扩展属性值")), true)));
    args.append(QStringLiteral("@level0type = N'SCHEMA'"));
    args.append(QStringLiteral("@level0name = %1")
                    .arg(quoteNString(schemaName.trimmed(), trText(QStringLiteral("架构名称")))));
    args.append(QStringLiteral("@level1type = N'TABLE'"));
    args.append(QStringLiteral("@level1name = %1")
                    .arg(quoteNString(tableName.trimmed(), trText(QStringLiteral("表名称")))));
    if (!columnName.trimmed().isEmpty()) {
        args.append(QStringLiteral("@level2type = N'COLUMN'"));
        args.append(QStringLiteral("@level2name = %1")
                        .arg(quoteNString(columnName.trimmed(), trText(QStringLiteral("列名称")))));
    }
    return QStringLiteral("EXEC %1\n    %2;").arg(proc, args.join(QStringLiteral(",\n    ")));
}

QString buildSqlServerDropExtendedPropertySql(const QString &schemaName,
                                              const QString &tableName,
                                              const QString &columnName,
                                              const QString &propertyName) {
    ensureValidSingleLine(schemaName, trText(QStringLiteral("架构名称")), true);
    ensureValidSingleLine(tableName, trText(QStringLiteral("表名称")), true);
    ensureValidSingleLine(columnName, trText(QStringLiteral("列名称")), false);
    ensureValidSingleLine(propertyName, trText(QStringLiteral("扩展属性名称")), true);

    QStringList args;
    args.append(QStringLiteral("@name = %1")
                    .arg(quoteNString(propertyName.trimmed(), trText(QStringLiteral("扩展属性名称")))));
    args.append(QStringLiteral("@level0type = N'SCHEMA'"));
    args.append(QStringLiteral("@level0name = %1")
                    .arg(quoteNString(schemaName.trimmed(), trText(QStringLiteral("架构名称")))));
    args.append(QStringLiteral("@level1type = N'TABLE'"));
    args.append(QStringLiteral("@level1name = %1")
                    .arg(quoteNString(tableName.trimmed(), trText(QStringLiteral("表名称")))));
    if (!columnName.trimmed().isEmpty()) {
        args.append(QStringLiteral("@level2type = N'COLUMN'"));
        args.append(QStringLiteral("@level2name = %1")
                        .arg(quoteNString(columnName.trimmed(), trText(QStringLiteral("列名称")))));
    }
    return QStringLiteral("EXEC sys.sp_dropextendedproperty\n    %1;")
        .arg(args.join(QStringLiteral(",\n    ")));
}

// ---------------------------------------------------------------------------
// 4. XML Deadlock Graph & Index Fragmentation
// ---------------------------------------------------------------------------

SqlServerDeadlockReport parseSqlServerDeadlockXml(const QString &xmlText) {
    SqlServerDeadlockReport report;
    const QString trimmed = xmlText.trimmed();
    if (trimmed.isEmpty()) {
        report.error = trText(QStringLiteral("死锁图 XML 内容为空"));
        return report;
    }

    QXmlStreamReader reader(trimmed);
    QSet<QString> victimIds;
    bool sawDeadlock = false;
    bool inVictimList = false;
    bool inProcessList = false;
    bool inResourceList = false;
    bool inProcess = false;
    bool inInputBuf = false;
    SqlServerDeadlockProcess currentProc;

    while (!reader.atEnd()) {
        const auto token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const QString tag = reader.name().toString().toLower();
            if (tag == QLatin1String("deadlock")) {
                sawDeadlock = true;
                const QString attrVictim =
                    reader.attributes().value(QLatin1String("victim")).toString().trimmed();
                if (!attrVictim.isEmpty()) {
                    victimIds.insert(attrVictim);
                    if (report.victimId.isEmpty())
                        report.victimId = attrVictim;
                }
            } else if (tag == QLatin1String("victim-list")) {
                inVictimList = true;
            } else if (inVictimList && tag == QLatin1String("victimprocess")) {
                const QString id =
                    reader.attributes().value(QLatin1String("id")).toString().trimmed();
                if (!id.isEmpty()) {
                    victimIds.insert(id);
                    if (report.victimId.isEmpty())
                        report.victimId = id;
                }
            } else if (tag == QLatin1String("process-list")) {
                inProcessList = true;
            } else if (inProcessList && tag == QLatin1String("process")) {
                inProcess = true;
                currentProc = SqlServerDeadlockProcess{};
                const auto attrs = reader.attributes();
                currentProc.id = attrs.value(QLatin1String("id")).toString().trimmed();
                currentProc.spid = attrs.value(QLatin1String("spid")).toString().trimmed();
                currentProc.loginName = attrs.value(QLatin1String("loginname")).toString().trimmed();
                currentProc.hostName = attrs.value(QLatin1String("hostname")).toString().trimmed();
                currentProc.waitResource =
                    attrs.value(QLatin1String("waitresource")).toString().trimmed();
                currentProc.status = attrs.value(QLatin1String("status")).toString().trimmed();
            } else if (inProcess && tag == QLatin1String("inputbuf")) {
                inInputBuf = true;
            } else if (tag == QLatin1String("resource-list")) {
                inResourceList = true;
            } else if (inResourceList) {
                SqlServerDeadlockResource res;
                const auto attrs = reader.attributes();
                res.kind = reader.name().toString();
                res.objectName = attrs.value(QLatin1String("objectname")).toString().trimmed();
                res.indexName = attrs.value(QLatin1String("indexname")).toString().trimmed();
                res.mode = attrs.value(QLatin1String("mode")).toString().trimmed();

                int depth = 1;
                while (!reader.atEnd() && depth > 0) {
                    const auto innerToken = reader.readNext();
                    if (innerToken == QXmlStreamReader::StartElement) {
                        const QString innerTag = reader.name().toString().toLower();
                        if (innerTag == QLatin1String("owner-list")) {
                            const QString owners =
                                collectChildIdModeList(reader, QStringLiteral("owner"));
                            if (!owners.isEmpty())
                                res.ownerIds = res.ownerIds.isEmpty()
                                                   ? owners
                                                   : (res.ownerIds + QStringLiteral(", ") + owners);
                        } else if (innerTag == QLatin1String("waiter-list")) {
                            const QString waiters =
                                collectChildIdModeList(reader, QStringLiteral("waiter"));
                            if (!waiters.isEmpty())
                                res.waiterIds = res.waiterIds.isEmpty()
                                                    ? waiters
                                                    : (res.waiterIds + QStringLiteral(", ") + waiters);
                        } else {
                            ++depth;
                        }
                    } else if (innerToken == QXmlStreamReader::EndElement) {
                        --depth;
                    }
                }
                report.resources.append(res);
            }
        } else if (token == QXmlStreamReader::Characters) {
            if (inInputBuf)
                currentProc.inputBuf.append(reader.text().toString());
        } else if (token == QXmlStreamReader::EndElement) {
            const QString tag = reader.name().toString().toLower();
            if (tag == QLatin1String("victim-list")) {
                inVictimList = false;
            } else if (tag == QLatin1String("inputbuf")) {
                inInputBuf = false;
            } else if (inProcess && tag == QLatin1String("process")) {
                currentProc.inputBuf = currentProc.inputBuf.trimmed();
                report.processes.append(currentProc);
                inProcess = false;
            } else if (tag == QLatin1String("process-list")) {
                inProcessList = false;
            } else if (tag == QLatin1String("resource-list")) {
                inResourceList = false;
            }
        }
    }

    if (reader.hasError()) {
        report.valid = false;
        report.error = trText(QStringLiteral("XML 解析失败（第 %1 行，第 %2 列）：%3"))
                           .arg(reader.lineNumber())
                           .arg(reader.columnNumber())
                           .arg(reader.errorString());
        return report;
    }

    if (!sawDeadlock) {
        report.valid = false;
        report.error = trText(QStringLiteral("未找到有效的 <deadlock> 节点"));
        return report;
    }

    for (int i = 0; i < int(report.processes.size()); ++i) {
        auto &proc = report.processes[i];
        if (!proc.id.isEmpty() && victimIds.contains(proc.id))
            proc.isVictim = true;
    }
    report.valid = true;
    return report;
}

QString buildSqlServerIndexFragSql(double minFragPercent, qint64 minPages) {
    const double safeFrag =
        std::isfinite(minFragPercent) ? std::max(0.0, std::min(100.0, minFragPercent)) : 10.0;
    const qint64 safePages = std::max<qint64>(0, minPages);

    return QStringLiteral(
               "SELECT TOP (200)\n"
               "       s.name AS schema_name,\n"
               "       t.name AS table_name,\n"
               "       ISNULL(i.name, N'(HEAP)') AS index_name,\n"
               "       ips.index_type_desc AS index_type,\n"
               "       ROUND(ips.avg_fragmentation_in_percent, 2) AS avg_fragmentation_percent,\n"
               "       ips.page_count AS page_count,\n"
               "       CASE WHEN ips.avg_fragmentation_in_percent >= 30.0 THEN N'REBUILD'\n"
               "            WHEN ips.avg_fragmentation_in_percent >= 5.0 THEN N'REORGANIZE'\n"
               "            ELSE N'NONE' END AS recommended_action\n"
               "FROM sys.dm_db_index_physical_stats(DB_ID(), NULL, NULL, NULL, 'LIMITED') ips\n"
               "JOIN sys.tables t ON t.object_id = ips.object_id\n"
               "JOIN sys.schemas s ON s.schema_id = t.schema_id\n"
               "JOIN sys.indexes i ON i.object_id = ips.object_id AND i.index_id = ips.index_id\n"
               "WHERE ips.avg_fragmentation_in_percent >= %1\n"
               "  AND ips.page_count >= %2\n"
               "ORDER BY ips.avg_fragmentation_in_percent DESC, ips.page_count DESC;")
        .arg(QString::number(safeFrag, 'f', 2))
        .arg(safePages);
}

QVector<SqlServerIndexFragEntry> parseSqlServerIndexFragRows(const QueryResult &result) {
    QVector<SqlServerIndexFragEntry> out;
    const int idxSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int idxTable = findColumnIndex(result, QStringList{QStringLiteral("table_name")});
    const int idxIndex = findColumnIndex(result, QStringList{QStringLiteral("index_name")});
    const int idxType = findColumnIndex(result, QStringList{QStringLiteral("index_type"), QStringLiteral("index_type_desc")});
    const int idxFrag = findColumnIndex(result, QStringList{QStringLiteral("avg_fragmentation_percent"), QStringLiteral("avg_fragmentation_in_percent")});
    const int idxPages = findColumnIndex(result, QStringList{QStringLiteral("page_count")});
    const int idxAction = findColumnIndex(result, QStringList{QStringLiteral("recommended_action")});

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        SqlServerIndexFragEntry entry;
        entry.schemaName = stringCell(row, idxSchema);
        entry.tableName = stringCell(row, idxTable);
        entry.indexName = stringCell(row, idxIndex);
        entry.indexType = stringCell(row, idxType);
        entry.avgFragmentationPercent = doubleCell(row, idxFrag);
        entry.pageCount = int64Cell(row, idxPages);
        entry.recommendedAction = stringCell(row, idxAction);
        if (entry.recommendedAction.isEmpty())
            entry.recommendedAction = recommendActionForFrag(entry.avgFragmentationPercent);
        out.append(entry);
    }
    return out;
}

QString buildSqlServerIndexMaintainSql(const QString &schemaName,
                                       const QString &tableName,
                                       const QString &indexName,
                                       bool rebuild,
                                       bool online) {
    const QString schemaIdent = quoteBracketIdent(schemaName, trText(QStringLiteral("架构名称")));
    const QString tableIdent = quoteBracketIdent(tableName, trText(QStringLiteral("表名称")));
    const QString indexIdent = quoteBracketIdent(indexName, trText(QStringLiteral("索引名称")));

    if (rebuild) {
        if (online) {
            return QStringLiteral("ALTER INDEX %1 ON %2.%3 REBUILD WITH (ONLINE = ON);")
                .arg(indexIdent, schemaIdent, tableIdent);
        }
        return QStringLiteral("ALTER INDEX %1 ON %2.%3 REBUILD;")
            .arg(indexIdent, schemaIdent, tableIdent);
    }
    return QStringLiteral("ALTER INDEX %1 ON %2.%3 REORGANIZE;")
        .arg(indexIdent, schemaIdent, tableIdent);
}

QString buildSqlServerUpdateStatisticsSql(const QString &schemaName,
                                          const QString &tableName,
                                          bool fullScan) {
    const QString schemaIdent = quoteBracketIdent(schemaName, trText(QStringLiteral("架构名称")));
    const QString tableIdent = quoteBracketIdent(tableName, trText(QStringLiteral("表名称")));
    if (fullScan) {
        return QStringLiteral("UPDATE STATISTICS %1.%2 WITH FULLSCAN;")
            .arg(schemaIdent, tableIdent);
    }
    return QStringLiteral("UPDATE STATISTICS %1.%2;").arg(schemaIdent, tableIdent);
}

// ---------------------------------------------------------------------------
// 5. Bounded live query helpers
// ---------------------------------------------------------------------------

QVector<SqlServerBackupFileInfo> fetchSqlServerBackupFiles(const ConnectionProfile &profile,
                                                           const QString &backupPath,
                                                           const Cancellation &cancel,
                                                           QString *errorOut) {
    try {
        const QString sql = buildSqlServerRestoreFileListOnlySql(backupPath);
        const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
        if (!res.error.isEmpty() || res.cancelled)
            return {};
        return parseSqlServerBackupFileList(res);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QVector<SqlServerQueryStoreEntry> fetchSqlServerQueryStore(const ConnectionProfile &profile,
                                                           int limit,
                                                           const QString &sortBy,
                                                           const Cancellation &cancel,
                                                           QString *errorOut) {
    const QString sql = buildSqlServerQueryStoreTopSql(limit, sortBy);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseSqlServerQueryStoreRows(res);
}

QVector<SqlServerLinkedServerInfo> fetchSqlServerLinkedServers(const ConnectionProfile &profile,
                                                               const Cancellation &cancel,
                                                               QString *errorOut) {
    const QString sql = buildSqlServerLinkedServersSql();
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseSqlServerLinkedServers(res);
}

QVector<SqlServerExtendedProperty> fetchSqlServerExtendedProperties(
    const ConnectionProfile &profile,
    const QString &schemaName,
    const QString &objectName,
    const Cancellation &cancel,
    QString *errorOut) {
    try {
        const QString sql = buildSqlServerExtendedPropertiesSql(schemaName, objectName);
        const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
        if (!res.error.isEmpty() || res.cancelled)
            return {};
        return parseSqlServerExtendedProperties(res);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QVector<SqlServerIndexFragEntry> fetchSqlServerIndexFragmentation(const ConnectionProfile &profile,
                                                                  double minFragPercent,
                                                                  qint64 minPages,
                                                                  const Cancellation &cancel,
                                                                  QString *errorOut) {
    const QString sql = buildSqlServerIndexFragSql(minFragPercent, minPages);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseSqlServerIndexFragRows(res);
}

QueryResult executeSqlServerDbaSql(const ConnectionProfile &profile,
                                   const QString &sql,
                                   const Cancellation &cancel,
                                   QueryLimits limits) {
    if (sql.trimmed().isEmpty()) {
        QueryResult err;
        err.error = trText(QStringLiteral("SQL 语句不能为空"));
        return err;
    }
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

} // namespace quesail
