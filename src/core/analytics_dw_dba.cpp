// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/analytics_dw_dba.hpp"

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

constexpr int kDefaultDbaMaxRows = 200;
constexpr qint64 kDefaultDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultDbaMaxCellBytes = 32768;
constexpr int kMaxIdentifierLength = 128;
constexpr int kMaxSessionIdLength = 128;
constexpr int kMaxPathLength = 512;

QueryLimits defaultDbaLimits() {
    return QueryLimits{kDefaultDbaMaxRows, kDefaultDbaMaxBytes, kDefaultDbaMaxCellBytes};
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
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

void ensureValidSingleLine(const QString &value, const QString &label, bool required, int maxLen = kMaxPathLength) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    if (int(value.trimmed().size()) > maxLen) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过 %2 个字符限制")).arg(label).arg(maxLen).toStdString());
    }
}

QString quoteSqlString(const QString &value, const QString &label) {
    ensureValidSingleLine(value, label, false);
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString quoteStandardSqlString(const QString &value, const QString &label) {
    ensureValidSingleLine(value, label, false);
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString sanitizeCliToken(const QString &raw, const QString &fallback) {
    QString clean = redactAnalyticsDwDbaSecrets(raw.trimmed());
    if (clean.isEmpty() || containsControlChars(clean, false))
        return fallback;
    clean.replace(QLatin1Char('\''), QString{});
    clean.replace(QLatin1Char('"'), QString{});
    clean.replace(QLatin1Char(';'), QString{});
    clean.replace(QLatin1Char('`'), QString{});
    clean.replace(QLatin1Char('$'), QString{});
    return clean.isEmpty() ? fallback : clean;
}

QString sanitizeExportFormat(const QString &rawFormat) {
    const QString fmt = rawFormat.trimmed().toLower();
    if (fmt == QLatin1String("csv") || fmt == QLatin1String("parquet") ||
        fmt == QLatin1String("tsv") || fmt == QLatin1String("ndjson") ||
        fmt == QLatin1String("json")) {
        return fmt;
    }
    if (fmt.isEmpty())
        return QStringLiteral("parquet");
    throw std::runtime_error(
        trText(QStringLiteral("不支持的导出格式：%1")).arg(rawFormat.trimmed()).toStdString());
}

void ensureSafeTargetPath(const QString &path) {
    ensureValidSingleLine(path, trText(QStringLiteral("导出路径")), false, kMaxPathLength);
    const QString trimmed = path.trimmed();
    if (trimmed.contains(QLatin1Char(';'))) {
        throw std::runtime_error(
            trText(QStringLiteral("导出路径不允许包含分号")).toStdString());
    }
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

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QueryResult runBoundedAnalyticsDwQuery(const ConnectionProfile &profile,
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
            err.error = trText(QStringLiteral("无法创建分析型数仓数据库会话"));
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
        err.error = trText(QStringLiteral("执行分析型数仓 DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Classification
// ---------------------------------------------------------------------------

bool isAnalyticsDwDbaKind(DatabaseKind kind) {
    return kind == DatabaseKind::Databend || kind == DatabaseKind::Vertica ||
           kind == DatabaseKind::Teradata || kind == DatabaseKind::Exasol;
}

AnalyticsDwDbaEngine analyticsDwDbaEngineForKind(DatabaseKind kind) {
    static constexpr struct { DatabaseKind kind; AnalyticsDwDbaEngine engine; } kTable[] = {
        {DatabaseKind::Vertica, AnalyticsDwDbaEngine::Vertica},
        {DatabaseKind::Teradata, AnalyticsDwDbaEngine::Teradata},
        {DatabaseKind::Exasol, AnalyticsDwDbaEngine::Exasol},
    };
    for (int i = 0; i < int(sizeof(kTable) / sizeof(kTable[0])); ++i) {
        if (kTable[i].kind == kind)
            return kTable[i].engine;
    }
    return AnalyticsDwDbaEngine::Databend;
}

QString analyticsDwDbaEngineKey(AnalyticsDwDbaEngine engine) {
    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        return QStringLiteral("databend");
    case AnalyticsDwDbaEngine::Vertica:
        return QStringLiteral("vertica");
    case AnalyticsDwDbaEngine::Teradata:
        return QStringLiteral("teradata");
    case AnalyticsDwDbaEngine::Exasol:
        return QStringLiteral("exasol");
    }
    return QStringLiteral("databend");
}

QString analyticsDwDbaEngineDisplayName(AnalyticsDwDbaEngine engine) {
    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        return QStringLiteral("Databend");
    case AnalyticsDwDbaEngine::Vertica:
        return QStringLiteral("Vertica");
    case AnalyticsDwDbaEngine::Teradata:
        return QStringLiteral("Teradata");
    case AnalyticsDwDbaEngine::Exasol:
        return QStringLiteral("Exasol");
    }
    return QStringLiteral("Databend");
}

// ---------------------------------------------------------------------------
// Identifier Validation, Quoting & Credential Redaction
// ---------------------------------------------------------------------------

QString quoteAnalyticsDwDbaIdentifier(AnalyticsDwDbaEngine engine,
                                      const QString &identifier,
                                      const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    ensureValidSingleLine(identifier, fieldLabel, true, kMaxIdentifierLength);
    QString trimmed = identifier.trimmed();
    if (engine == AnalyticsDwDbaEngine::Databend) {
        trimmed.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QLatin1Char('`') + trimmed + QLatin1Char('`');
    }
    trimmed.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + trimmed + QLatin1Char('"');
}

QString quoteAnalyticsDwDbaQualifiedName(AnalyticsDwDbaEngine engine,
                                         const QString &schemaName,
                                         const QString &tableName) {
    const QString trimmedTable = tableName.trimmed();
    if (trimmedTable.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("表名不能为空")).toStdString());
    }
    const QString trimmedSchema = schemaName.trimmed();
    if (trimmedSchema.isEmpty())
        return quoteAnalyticsDwDbaIdentifier(engine, trimmedTable, trText(QStringLiteral("表名")));
    return quoteAnalyticsDwDbaIdentifier(engine, trimmedSchema, trText(QStringLiteral("库/模式名"))) +
           QLatin1Char('.') +
           quoteAnalyticsDwDbaIdentifier(engine, trimmedTable, trText(QStringLiteral("表名")));
}

QString redactAnalyticsDwDbaSecrets(const QString &text) {
    if (text.isEmpty())
        return text;
    QString out = text;

    // Key/value credential assignments (catches underscore-joined names such as aws_secret_key, db_password).
    static const QRegularExpression kKvSecretRe(
        R"re(((?:^|[^A-Za-z0-9])(?:password|passwd|pwd|secret|token|access_key|secret_key|aws_access_key_id|aws_secret_access_key|aws_secret_key|api_key|credential)\s*=\s*)(?:'[^']*'|"[^"]*"|[^\s,;)]+))re",
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kKvSecretRe, QStringLiteral("\\1'<PASSWORD>'"));

    // SQL IDENTIFIED BY '<secret>'
    static const QRegularExpression kIdentifiedByRe(
        R"re(((?:^|[^A-Za-z0-9])identified\s+by\s+)(?:'[^']*'|"[^"]*"|\S+))re",
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kIdentifiedByRe, QStringLiteral("\\1'<PASSWORD>'"));

    // CLI password flags (--password val, --passwd val, -w val; case-sensitive -P for Exasol so -p port is preserved)
    static const QRegularExpression kCliFlagRe(
        R"re(((?:^|[^A-Za-z0-9])(?:--password|--passwd|-w)(?:\s+|=))(?:'[^']*'|"[^"]*"|\S+))re",
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kCliFlagRe, QStringLiteral("\\1<PASSWORD>"));
    static const QRegularExpression kUpperPFlagRe(
        R"re(((?:^|[^A-Za-z0-9])-P(?:\s+|=))(?:'[^']*'|"[^"]*"|\S+))re");
    out.replace(kUpperPFlagRe, QStringLiteral("\\1<PASSWORD>"));

    // Teradata .LOGON host/user,password
    static const QRegularExpression kLogonRe(
        R"re(((?:^|[^A-Za-z0-9])\.logon\s+[^\s/,]+/[^\s,;]+,)([^\s;]+))re",
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kLogonRe, QStringLiteral("\\1<PASSWORD>"));

    return out;
}

// ---------------------------------------------------------------------------
// 1. Cluster Nodes & Resources
// ---------------------------------------------------------------------------

QString buildAnalyticsDwDbaNodesSql(AnalyticsDwDbaEngine engine, int limit) {
    const int n = clampLimit(limit, 1, 500);
    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        return QStringLiteral(
                   "SELECT name, host, port, priority, version\n"
                   "FROM system.clusters\n"
                   "ORDER BY name, host\n"
                   "LIMIT %1;")
            .arg(n);
    case AnalyticsDwDbaEngine::Vertica:
        return QStringLiteral(
                   "SELECT node_name, node_type, node_address, node_state, export_address\n"
                   "FROM NODES\n"
                   "ORDER BY node_name\n"
                   "LIMIT %1;")
            .arg(n);
    case AnalyticsDwDbaEngine::Teradata:
        return QStringLiteral(
                   "SELECT TOP %1 DatabaseName, Vproc, CurrentPerm, MaxPerm, PeakPerm\n"
                   "FROM DBC.DiskSpaceV\n"
                   "ORDER BY CurrentPerm DESC;")
            .arg(n);
    case AnalyticsDwDbaEngine::Exasol:
        return QStringLiteral(
                   "SELECT interval_start, cpu, temp_db_ram, hdd_read, hdd_write, net\n"
                   "FROM EXA_LOADAVG\n"
                   "ORDER BY interval_start DESC\n"
                   "LIMIT %1;")
            .arg(n);
    }
    return {};
}

QVector<AnalyticsDwDbaNodeInfo> parseAnalyticsDwDbaNodes(AnalyticsDwDbaEngine engine,
                                                         const QueryResult &result) {
    QVector<AnalyticsDwDbaNodeInfo> items;
    items.reserve(int(result.rows.size()));

    if (engine == AnalyticsDwDbaEngine::Databend) {
        const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
        const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host")});
        const int iPort = findColumnIndex(result, QStringList{QStringLiteral("port")});
        const int iPriority = findColumnIndex(result, QStringList{QStringLiteral("priority")});
        const int iVersion = findColumnIndex(result, QStringList{QStringLiteral("version")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaNodeInfo info;
            info.name = stringCell(row, iName);
            info.roleOrType = QStringLiteral("databend-node");
            const QString host = stringCell(row, iHost);
            const QString port = stringCell(row, iPort);
            info.address = port.isEmpty() ? host : QStringLiteral("%1:%2").arg(host, port);
            info.state = iPriority >= 0 ? QStringLiteral("priority=%1").arg(stringCell(row, iPriority)) : QStringLiteral("UP");
            info.versionOrDetail = stringCell(row, iVersion);
            items.append(info);
        }
        return items;
    }

    if (engine == AnalyticsDwDbaEngine::Vertica) {
        const int iName = findColumnIndex(result, QStringList{QStringLiteral("node_name")});
        const int iType = findColumnIndex(result, QStringList{QStringLiteral("node_type")});
        const int iAddr = findColumnIndex(result, QStringList{QStringLiteral("node_address")});
        const int iState = findColumnIndex(result, QStringList{QStringLiteral("node_state")});
        const int iExport = findColumnIndex(result, QStringList{QStringLiteral("export_address"), QStringLiteral("catalog_path")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaNodeInfo info;
            info.name = stringCell(row, iName);
            info.roleOrType = stringCell(row, iType);
            info.address = stringCell(row, iAddr);
            info.state = stringCell(row, iState);
            info.versionOrDetail = stringCell(row, iExport);
            items.append(info);
        }
        return items;
    }

    if (engine == AnalyticsDwDbaEngine::Teradata) {
        const int iDb = findColumnIndex(result, QStringList{QStringLiteral("DatabaseName")});
        const int iVproc = findColumnIndex(result, QStringList{QStringLiteral("Vproc")});
        const int iCur = findColumnIndex(result, QStringList{QStringLiteral("CurrentPerm")});
        const int iMax = findColumnIndex(result, QStringList{QStringLiteral("MaxPerm")});
        const int iPeak = findColumnIndex(result, QStringList{QStringLiteral("PeakPerm")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaNodeInfo info;
            info.name = stringCell(row, iDb);
            info.roleOrType = QStringLiteral("AMP");
            info.address = stringCell(row, iVproc);
            info.state = QStringLiteral("perm=%1/%2").arg(stringCell(row, iCur), stringCell(row, iMax));
            info.versionOrDetail = QStringLiteral("peak=%1").arg(stringCell(row, iPeak));
            items.append(info);
        }
        return items;
    }

    // Exasol EXA_LOADAVG
    const int iTime = findColumnIndex(result, QStringList{QStringLiteral("interval_start")});
    const int iCpu = findColumnIndex(result, QStringList{QStringLiteral("cpu")});
    const int iRam = findColumnIndex(result, QStringList{QStringLiteral("temp_db_ram")});
    const int iRead = findColumnIndex(result, QStringList{QStringLiteral("hdd_read")});
    const int iWrite = findColumnIndex(result, QStringList{QStringLiteral("hdd_write")});
    const int iNet = findColumnIndex(result, QStringList{QStringLiteral("net")});
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        AnalyticsDwDbaNodeInfo info;
        info.name = stringCell(row, iTime);
        info.roleOrType = QStringLiteral("EXA_LOADAVG");
        info.address = QStringLiteral("cpu=%1%").arg(stringCell(row, iCpu));
        info.state = QStringLiteral("ram=%1").arg(stringCell(row, iRam));
        info.versionOrDetail = QStringLiteral("r=%1 w=%2 net=%3")
                                   .arg(stringCell(row, iRead), stringCell(row, iWrite), stringCell(row, iNet));
        items.append(info);
    }
    return items;
}

QString buildAnalyticsDwDbaResourcesSql(AnalyticsDwDbaEngine engine,
                                        const QString &filter,
                                        int limit) {
    const int n = clampLimit(limit, 1, 500);
    const QString trimmedFilter = filter.trimmed();
    if (!trimmedFilter.isEmpty())
        ensureValidSingleLine(trimmedFilter, trText(QStringLiteral("过滤条件")), false, kMaxIdentifierLength);

    switch (engine) {
    case AnalyticsDwDbaEngine::Databend: {
        QString sql = QStringLiteral(
            "SELECT name, state, size, max_cluster_size, min_cluster_size, running_clusters\n"
            "FROM system.warehouses\n");
        if (!trimmedFilter.isEmpty())
            sql += QStringLiteral("WHERE name = %1\n").arg(quoteSqlString(trimmedFilter, trText(QStringLiteral("计算集群过滤"))));
        sql += QStringLiteral("ORDER BY name\nLIMIT %1;").arg(n);
        return sql;
    }
    case AnalyticsDwDbaEngine::Vertica: {
        QString sql = QStringLiteral(
            "SELECT name, memorysize, maxmemorysize, executionparallelism, runtimepriority, plannedconcurrency\n"
            "FROM RESOURCE_POOLS\n");
        if (!trimmedFilter.isEmpty())
            sql += QStringLiteral("WHERE name = %1\n").arg(quoteStandardSqlString(trimmedFilter, trText(QStringLiteral("资源池过滤"))));
        sql += QStringLiteral("ORDER BY name\nLIMIT %1;").arg(n);
        return sql;
    }
    case AnalyticsDwDbaEngine::Teradata: {
        QString sql = QStringLiteral(
            "SELECT TOP %1 DatabaseName, SUM(CurrentPerm) AS CurrentPerm, SUM(MaxPerm) AS MaxPerm, "
            "SUM(PeakPerm) AS PeakPerm, SUM(CurrentSpool) AS CurrentSpool\n"
            "FROM DBC.DiskSpaceV\n").arg(n);
        if (!trimmedFilter.isEmpty())
            sql += QStringLiteral("WHERE DatabaseName = %1\n").arg(quoteStandardSqlString(trimmedFilter, trText(QStringLiteral("数据库过滤"))));
        sql += QStringLiteral("GROUP BY DatabaseName\nORDER BY CurrentPerm DESC;");
        return sql;
    }
    case AnalyticsDwDbaEngine::Exasol:
        return QStringLiteral(
                   "SELECT interval_start, cpu, temp_db_ram, hdd_read, hdd_write, net\n"
                   "FROM EXA_LOADAVG\n"
                   "ORDER BY interval_start DESC\n"
                   "LIMIT %1;")
            .arg(n);
    }
    return {};
}

QVector<AnalyticsDwDbaResourceInfo> parseAnalyticsDwDbaResources(AnalyticsDwDbaEngine engine,
                                                                 const QueryResult &result) {
    QVector<AnalyticsDwDbaResourceInfo> items;
    items.reserve(int(result.rows.size()));

    if (engine == AnalyticsDwDbaEngine::Databend) {
        const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
        const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
        const int iSize = findColumnIndex(result, QStringList{QStringLiteral("size")});
        const int iMin = findColumnIndex(result, QStringList{QStringLiteral("min_cluster_size")});
        const int iMax = findColumnIndex(result, QStringList{QStringLiteral("max_cluster_size")});
        const int iRun = findColumnIndex(result, QStringList{QStringLiteral("running_clusters")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaResourceInfo info;
            info.name = stringCell(row, iName);
            info.metricA = stringCell(row, iSize);
            info.metricB = QStringLiteral("%1-%2").arg(stringCell(row, iMin), stringCell(row, iMax));
            info.metricC = stringCell(row, iRun);
            info.stateOrNote = stringCell(row, iState);
            items.append(info);
        }
        return items;
    }

    if (engine == AnalyticsDwDbaEngine::Vertica) {
        const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
        const int iMem = findColumnIndex(result, QStringList{QStringLiteral("memorysize")});
        const int iMaxMem = findColumnIndex(result, QStringList{QStringLiteral("maxmemorysize")});
        const int iPar = findColumnIndex(result, QStringList{QStringLiteral("executionparallelism"), QStringLiteral("plannedconcurrency")});
        const int iPrio = findColumnIndex(result, QStringList{QStringLiteral("runtimepriority"), QStringLiteral("priority")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaResourceInfo info;
            info.name = stringCell(row, iName);
            info.metricA = stringCell(row, iMem);
            info.metricB = stringCell(row, iMaxMem);
            info.metricC = stringCell(row, iPar);
            info.stateOrNote = stringCell(row, iPrio);
            items.append(info);
        }
        return items;
    }

    if (engine == AnalyticsDwDbaEngine::Teradata) {
        const int iDb = findColumnIndex(result, QStringList{QStringLiteral("DatabaseName")});
        const int iCur = findColumnIndex(result, QStringList{QStringLiteral("CurrentPerm")});
        const int iMax = findColumnIndex(result, QStringList{QStringLiteral("MaxPerm")});
        const int iPeak = findColumnIndex(result, QStringList{QStringLiteral("PeakPerm")});
        const int iSpool = findColumnIndex(result, QStringList{QStringLiteral("CurrentSpool")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaResourceInfo info;
            info.name = stringCell(row, iDb);
            info.metricA = stringCell(row, iCur);
            info.metricB = stringCell(row, iMax);
            info.metricC = stringCell(row, iPeak);
            info.stateOrNote = iSpool >= 0 ? QStringLiteral("spool=%1").arg(stringCell(row, iSpool)) : QString{};
            items.append(info);
        }
        return items;
    }

    // Exasol EXA_LOADAVG
    const int iTime = findColumnIndex(result, QStringList{QStringLiteral("interval_start")});
    const int iCpu = findColumnIndex(result, QStringList{QStringLiteral("cpu")});
    const int iRam = findColumnIndex(result, QStringList{QStringLiteral("temp_db_ram")});
    const int iRead = findColumnIndex(result, QStringList{QStringLiteral("hdd_read")});
    const int iWrite = findColumnIndex(result, QStringList{QStringLiteral("hdd_write")});
    const int iNet = findColumnIndex(result, QStringList{QStringLiteral("net")});
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        AnalyticsDwDbaResourceInfo info;
        info.name = stringCell(row, iTime);
        info.metricA = stringCell(row, iCpu);
        info.metricB = stringCell(row, iRam);
        info.metricC = QStringLiteral("%1/%2").arg(stringCell(row, iRead), stringCell(row, iWrite));
        info.stateOrNote = iNet >= 0 ? QStringLiteral("net=%1").arg(stringCell(row, iNet)) : QString{};
        items.append(info);
    }
    return items;
}

// ---------------------------------------------------------------------------
// 2. Storage, Compaction & Projection
// ---------------------------------------------------------------------------

QString buildAnalyticsDwDbaStorageSql(AnalyticsDwDbaEngine engine,
                                      const QString &schemaName,
                                      const QString &tableName,
                                      int limit) {
    const int n = clampLimit(limit, 1, 500);
    const QString db = schemaName.trimmed();
    const QString tbl = tableName.trimmed();
    if (!db.isEmpty())
        ensureValidSingleLine(db, trText(QStringLiteral("库/模式名")), false, kMaxIdentifierLength);
    if (!tbl.isEmpty())
        ensureValidSingleLine(tbl, trText(QStringLiteral("表名")), false, kMaxIdentifierLength);

    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        if (!db.isEmpty() && !tbl.isEmpty()) {
            return QStringLiteral(
                       "SELECT snapshot_id, timestamp, row_count, block_count, file_size, compressed_byte_size\n"
                       "FROM FUSE_SNAPSHOT(%1, %2)\n"
                       "ORDER BY timestamp DESC\n"
                       "LIMIT %3;")
                .arg(quoteSqlString(db, trText(QStringLiteral("库名"))),
                     quoteSqlString(tbl, trText(QStringLiteral("表名"))))
                .arg(n);
        }
        {
            QString sql = QStringLiteral(
                "SELECT database, name, engine, row_count, data_size, data_compressed_size\n"
                "FROM system.tables\n");
            QStringList conds;
            if (!db.isEmpty())
                conds.append(QStringLiteral("database = %1").arg(quoteSqlString(db, trText(QStringLiteral("库名")))));
            if (!tbl.isEmpty())
                conds.append(QStringLiteral("name = %1").arg(quoteSqlString(tbl, trText(QStringLiteral("表名")))));
            if (!conds.isEmpty())
                sql += QStringLiteral("WHERE %1\n").arg(conds.join(QStringLiteral(" AND ")));
            sql += QStringLiteral("ORDER BY data_compressed_size DESC\nLIMIT %1;").arg(n);
            return sql;
        }
    case AnalyticsDwDbaEngine::Vertica: {
        QString sql = QStringLiteral(
            "SELECT projection_schema, anchor_table_name, projection_name, row_count, used_bytes, ros_count\n"
            "FROM PROJECTION_STORAGE\n");
        QStringList conds;
        if (!db.isEmpty())
            conds.append(QStringLiteral("projection_schema = %1").arg(quoteStandardSqlString(db, trText(QStringLiteral("模式名")))));
        if (!tbl.isEmpty())
            conds.append(QStringLiteral("anchor_table_name = %1").arg(quoteStandardSqlString(tbl, trText(QStringLiteral("表名")))));
        if (!conds.isEmpty())
            sql += QStringLiteral("WHERE %1\n").arg(conds.join(QStringLiteral(" AND ")));
        sql += QStringLiteral("ORDER BY used_bytes DESC\nLIMIT %1;").arg(n);
        return sql;
    }
    case AnalyticsDwDbaEngine::Teradata: {
        QString sql = QStringLiteral(
            "SELECT TOP %1 DatabaseName, TableName, CurrentPerm, PeakPerm, SkewFactor\n"
            "FROM DBC.TableSizeV\n").arg(n);
        QStringList conds;
        if (!db.isEmpty())
            conds.append(QStringLiteral("DatabaseName = %1").arg(quoteStandardSqlString(db, trText(QStringLiteral("数据库名")))));
        if (!tbl.isEmpty())
            conds.append(QStringLiteral("TableName = %1").arg(quoteStandardSqlString(tbl, trText(QStringLiteral("表名")))));
        if (!conds.isEmpty())
            sql += QStringLiteral("WHERE %1\n").arg(conds.join(QStringLiteral(" AND ")));
        sql += QStringLiteral("ORDER BY CurrentPerm DESC;");
        return sql;
    }
    case AnalyticsDwDbaEngine::Exasol: {
        QString sql = QStringLiteral(
            "SELECT root_name, object_name, object_type, raw_object_size, mem_object_size, raw_object_size_limit\n"
            "FROM EXA_DBA_OBJECT_SIZES\n");
        QStringList conds;
        if (!db.isEmpty())
            conds.append(QStringLiteral("root_name = %1").arg(quoteStandardSqlString(db, trText(QStringLiteral("模式名")))));
        if (!tbl.isEmpty())
            conds.append(QStringLiteral("object_name = %1").arg(quoteStandardSqlString(tbl, trText(QStringLiteral("表名")))));
        if (!conds.isEmpty())
            sql += QStringLiteral("WHERE %1\n").arg(conds.join(QStringLiteral(" AND ")));
        sql += QStringLiteral("ORDER BY mem_object_size DESC\nLIMIT %1;").arg(n);
        return sql;
    }
    }
    return {};
}

QVector<AnalyticsDwDbaStorageInfo> parseAnalyticsDwDbaStorage(AnalyticsDwDbaEngine engine,
                                                              const QueryResult &result) {
    QVector<AnalyticsDwDbaStorageInfo> items;
    items.reserve(int(result.rows.size()));

    if (engine == AnalyticsDwDbaEngine::Databend) {
        const int iSnap = findColumnIndex(result, QStringList{QStringLiteral("snapshot_id")});
        if (iSnap >= 0) {
            const int iTs = findColumnIndex(result, QStringList{QStringLiteral("timestamp")});
            const int iRows = findColumnIndex(result, QStringList{QStringLiteral("row_count")});
            const int iBlocks = findColumnIndex(result, QStringList{QStringLiteral("block_count")});
            const int iSize = findColumnIndex(result, QStringList{QStringLiteral("compressed_byte_size"), QStringLiteral("file_size")});
            for (int r = 0; r < int(result.rows.size()); ++r) {
                const auto &row = result.rows.at(r);
                AnalyticsDwDbaStorageInfo info;
                info.schemaName = QStringLiteral("FUSE_SNAPSHOT");
                info.objectName = stringCell(row, iSnap);
                info.subObject = stringCell(row, iTs);
                info.rowCount = int64Cell(row, iRows);
                info.usedBytes = int64Cell(row, iSize);
                info.extraMetric = QStringLiteral("blocks=%1").arg(stringCell(row, iBlocks));
                items.append(info);
            }
            return items;
        }
        const int iDb = findColumnIndex(result, QStringList{QStringLiteral("database")});
        const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
        const int iEng = findColumnIndex(result, QStringList{QStringLiteral("engine")});
        const int iRows = findColumnIndex(result, QStringList{QStringLiteral("row_count")});
        const int iSize = findColumnIndex(result, QStringList{QStringLiteral("data_compressed_size"), QStringLiteral("data_size")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaStorageInfo info;
            info.schemaName = stringCell(row, iDb);
            info.objectName = stringCell(row, iName);
            info.subObject = stringCell(row, iEng);
            info.rowCount = int64Cell(row, iRows);
            info.usedBytes = int64Cell(row, iSize);
            items.append(info);
        }
        return items;
    }

    if (engine == AnalyticsDwDbaEngine::Vertica) {
        const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("projection_schema")});
        const int iTbl = findColumnIndex(result, QStringList{QStringLiteral("anchor_table_name")});
        const int iProj = findColumnIndex(result, QStringList{QStringLiteral("projection_name")});
        const int iRows = findColumnIndex(result, QStringList{QStringLiteral("row_count")});
        const int iUsed = findColumnIndex(result, QStringList{QStringLiteral("used_bytes")});
        const int iRos = findColumnIndex(result, QStringList{QStringLiteral("ros_count")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaStorageInfo info;
            info.schemaName = stringCell(row, iSchema);
            info.objectName = stringCell(row, iTbl);
            info.subObject = stringCell(row, iProj);
            info.rowCount = int64Cell(row, iRows);
            info.usedBytes = int64Cell(row, iUsed);
            info.extraMetric = QStringLiteral("ROS=%1").arg(stringCell(row, iRos));
            items.append(info);
        }
        return items;
    }

    if (engine == AnalyticsDwDbaEngine::Teradata) {
        const int iDb = findColumnIndex(result, QStringList{QStringLiteral("DatabaseName")});
        const int iTbl = findColumnIndex(result, QStringList{QStringLiteral("TableName")});
        const int iCur = findColumnIndex(result, QStringList{QStringLiteral("CurrentPerm")});
        const int iPeak = findColumnIndex(result, QStringList{QStringLiteral("PeakPerm")});
        const int iSkew = findColumnIndex(result, QStringList{QStringLiteral("SkewFactor")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaStorageInfo info;
            info.schemaName = stringCell(row, iDb);
            info.objectName = stringCell(row, iTbl);
            info.subObject = QStringLiteral("peak=%1").arg(stringCell(row, iPeak));
            info.usedBytes = int64Cell(row, iCur);
            info.extraMetric = QStringLiteral("skew=%1").arg(stringCell(row, iSkew));
            items.append(info);
        }
        return items;
    }

    // Exasol EXA_DBA_OBJECT_SIZES
    const int iRoot = findColumnIndex(result, QStringList{QStringLiteral("root_name")});
    const int iObj = findColumnIndex(result, QStringList{QStringLiteral("object_name")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("object_type")});
    const int iRaw = findColumnIndex(result, QStringList{QStringLiteral("raw_object_size")});
    const int iMem = findColumnIndex(result, QStringList{QStringLiteral("mem_object_size")});
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        AnalyticsDwDbaStorageInfo info;
        info.schemaName = stringCell(row, iRoot);
        info.objectName = stringCell(row, iObj);
        info.subObject = stringCell(row, iType);
        info.rowCount = int64Cell(row, iRaw);
        info.usedBytes = int64Cell(row, iMem);
        info.extraMetric = QStringLiteral("raw=%1").arg(stringCell(row, iRaw));
        items.append(info);
    }
    return items;
}

QString buildAnalyticsDwDbaOptimizeSql(AnalyticsDwDbaEngine engine,
                                       const QString &schemaName,
                                       const QString &tableName,
                                       bool deepOption) {
    const QString db = schemaName.trimmed();
    const QString tbl = tableName.trimmed();
    if (!db.isEmpty())
        ensureValidSingleLine(db, trText(QStringLiteral("库/模式名")), false, kMaxIdentifierLength);
    if (!tbl.isEmpty())
        ensureValidSingleLine(tbl, trText(QStringLiteral("表名")), false, kMaxIdentifierLength);

    switch (engine) {
    case AnalyticsDwDbaEngine::Databend: {
        const QString qName = quoteAnalyticsDwDbaQualifiedName(engine, db, tbl);
        return deepOption
                   ? QStringLiteral("OPTIMIZE TABLE %1 COMPACT SEGMENT;").arg(qName)
                   : QStringLiteral("OPTIMIZE TABLE %1 COMPACT;").arg(qName);
    }
    case AnalyticsDwDbaEngine::Vertica: {
        if (tbl.isEmpty())
            return QStringLiteral("SELECT DO_TM_TASK('mergeout');");
        const QString target = db.isEmpty() ? tbl : QStringLiteral("%1.%2").arg(db, tbl);
        return QStringLiteral("SELECT DO_TM_TASK('mergeout', %1);")
            .arg(quoteStandardSqlString(target, trText(QStringLiteral("目标对象"))));
    }
    case AnalyticsDwDbaEngine::Teradata: {
        const QString qName = quoteAnalyticsDwDbaQualifiedName(engine, db, tbl);
        return trText(QStringLiteral("-- Teradata 不支持表级 COMPACT/mergeout，建议结合倾斜度维护统计信息\n")) +
               QStringLiteral("COLLECT STATISTICS ON %1;").arg(qName);
    }
    case AnalyticsDwDbaEngine::Exasol: {
        if (!tbl.isEmpty()) {
            return QStringLiteral("REORGANIZE TABLE %1;")
                .arg(quoteAnalyticsDwDbaQualifiedName(engine, db, tbl));
        }
        if (!db.isEmpty()) {
            return QStringLiteral("REORGANIZE SCHEMA %1;")
                .arg(quoteAnalyticsDwDbaIdentifier(engine, db, trText(QStringLiteral("模式名"))));
        }
        return QStringLiteral("REORGANIZE DATABASE;");
    }
    }
    return {};
}

// ---------------------------------------------------------------------------
// 3. Slow Queries & Session Kill
// ---------------------------------------------------------------------------

QString buildAnalyticsDwDbaSessionsSql(AnalyticsDwDbaEngine engine,
                                       double minThreshold,
                                       int limit) {
    if (!std::isfinite(minThreshold) || minThreshold < 0.0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小耗时/CPU 阈值必须为非负有限数值")).toStdString());
    }
    const int n = clampLimit(limit, 1, 500);
    switch (engine) {
    case AnalyticsDwDbaEngine::Databend: {
        QString sql = QStringLiteral(
            "SELECT id, host, user, state, database, elapsed_time, query\n"
            "FROM system.processes\n");
        if (minThreshold > 0.0)
            sql += QStringLiteral("WHERE elapsed_time >= %1\n").arg(QString::number(minThreshold, 'f', 3));
        sql += QStringLiteral("ORDER BY elapsed_time DESC\nLIMIT %1;").arg(n);
        return sql;
    }
    case AnalyticsDwDbaEngine::Vertica:
        return QStringLiteral(
                   "SELECT session_id, node_name, user_name, client_hostname, statement_start, current_statement\n"
                   "FROM SESSIONS\n"
                   "ORDER BY statement_start ASC\n"
                   "LIMIT %1;")
            .arg(n);
    case AnalyticsDwDbaEngine::Teradata: {
        QString sql = QStringLiteral(
            "SELECT TOP %1 QueryID, SessionID, UserName, StartTime, TotalIOCount, AMPCPUTime, QueryText\n"
            "FROM DBC.QryLogV\n").arg(n);
        if (minThreshold > 0.0)
            sql += QStringLiteral("WHERE AMPCPUTime >= %1\n").arg(QString::number(minThreshold, 'f', 3));
        sql += QStringLiteral("ORDER BY AMPCPUTime DESC;");
        return sql;
    }
    case AnalyticsDwDbaEngine::Exasol:
        return QStringLiteral(
                   "SELECT session_id, user_name, client, status, duration, sql_text\n"
                   "FROM EXA_DBA_SESSIONS\n"
                   "ORDER BY duration DESC\n"
                   "LIMIT %1;")
            .arg(n);
    }
    return {};
}

QVector<AnalyticsDwDbaSessionInfo> parseAnalyticsDwDbaSessions(AnalyticsDwDbaEngine engine,
                                                               const QueryResult &result) {
    QVector<AnalyticsDwDbaSessionInfo> items;
    items.reserve(int(result.rows.size()));

    if (engine == AnalyticsDwDbaEngine::Databend) {
        const int iId = findColumnIndex(result, QStringList{QStringLiteral("id"), QStringLiteral("query_id")});
        const int iUser = findColumnIndex(result, QStringList{QStringLiteral("user")});
        const int iHost = findColumnIndex(result, QStringList{QStringLiteral("host")});
        const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
        const int iDur = findColumnIndex(result, QStringList{QStringLiteral("elapsed_time")});
        const int iQuery = findColumnIndex(result, QStringList{QStringLiteral("query")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaSessionInfo info;
            info.sessionOrQueryId = stringCell(row, iId);
            info.userName = stringCell(row, iUser);
            info.clientOrHost = stringCell(row, iHost);
            info.state = stringCell(row, iState);
            info.durationOrCpu = stringCell(row, iDur);
            info.queryText = stringCell(row, iQuery);
            items.append(info);
        }
        return items;
    }

    if (engine == AnalyticsDwDbaEngine::Vertica) {
        const int iId = findColumnIndex(result, QStringList{QStringLiteral("session_id")});
        const int iUser = findColumnIndex(result, QStringList{QStringLiteral("user_name")});
        const int iHost = findColumnIndex(result, QStringList{QStringLiteral("client_hostname"), QStringLiteral("node_name")});
        const int iNode = findColumnIndex(result, QStringList{QStringLiteral("node_name")});
        const int iStart = findColumnIndex(result, QStringList{QStringLiteral("statement_start"), QStringLiteral("transaction_start")});
        const int iStmt = findColumnIndex(result, QStringList{QStringLiteral("current_statement")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaSessionInfo info;
            info.sessionOrQueryId = stringCell(row, iId);
            info.userName = stringCell(row, iUser);
            info.clientOrHost = stringCell(row, iHost);
            info.state = stringCell(row, iNode);
            info.durationOrCpu = stringCell(row, iStart);
            info.queryText = stringCell(row, iStmt);
            items.append(info);
        }
        return items;
    }

    if (engine == AnalyticsDwDbaEngine::Teradata) {
        const int iId = findColumnIndex(result, QStringList{QStringLiteral("SessionID"), QStringLiteral("QueryID")});
        const int iUser = findColumnIndex(result, QStringList{QStringLiteral("UserName")});
        const int iStart = findColumnIndex(result, QStringList{QStringLiteral("StartTime")});
        const int iIo = findColumnIndex(result, QStringList{QStringLiteral("TotalIOCount")});
        const int iCpu = findColumnIndex(result, QStringList{QStringLiteral("AMPCPUTime")});
        const int iQuery = findColumnIndex(result, QStringList{QStringLiteral("QueryText")});
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            AnalyticsDwDbaSessionInfo info;
            info.sessionOrQueryId = stringCell(row, iId);
            info.userName = stringCell(row, iUser);
            info.clientOrHost = stringCell(row, iStart);
            info.state = iIo >= 0 ? QStringLiteral("IO=%1").arg(stringCell(row, iIo)) : QString{};
            info.durationOrCpu = stringCell(row, iCpu);
            info.queryText = stringCell(row, iQuery);
            items.append(info);
        }
        return items;
    }

    // Exasol EXA_DBA_SESSIONS
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("session_id")});
    const int iUser = findColumnIndex(result, QStringList{QStringLiteral("user_name")});
    const int iClient = findColumnIndex(result, QStringList{QStringLiteral("client")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status")});
    const int iDur = findColumnIndex(result, QStringList{QStringLiteral("duration")});
    const int iSql = findColumnIndex(result, QStringList{QStringLiteral("sql_text")});
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        AnalyticsDwDbaSessionInfo info;
        info.sessionOrQueryId = stringCell(row, iId);
        info.userName = stringCell(row, iUser);
        info.clientOrHost = stringCell(row, iClient);
        info.state = stringCell(row, iStatus);
        info.durationOrCpu = stringCell(row, iDur);
        info.queryText = stringCell(row, iSql);
        items.append(info);
    }
    return items;
}

QString buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine engine,
                                          const QString &sessionOrQueryId) {
    ensureValidSingleLine(sessionOrQueryId, trText(QStringLiteral("会话/查询 ID")), true, kMaxSessionIdLength);
    const QString id = sessionOrQueryId.trimmed();

    if (engine == AnalyticsDwDbaEngine::Databend) {
        static const QRegularExpression kDatabendIdRe(QStringLiteral("^[A-Za-z0-9._:-]+$"));
        if (!kDatabendIdRe.match(id).hasMatch()) {
            throw std::runtime_error(
                trText(QStringLiteral("Databend 查询 ID 包含非法字符")).toStdString());
        }
        return QStringLiteral("KILL QUERY '%1';").arg(id);
    }

    if (engine == AnalyticsDwDbaEngine::Vertica) {
        static const QRegularExpression kVerticaIdRe(QStringLiteral("^[A-Za-z0-9._:/-]+$"));
        if (!kVerticaIdRe.match(id).hasMatch()) {
            throw std::runtime_error(
                trText(QStringLiteral("Vertica 会话 ID 包含非法字符")).toStdString());
        }
        return QStringLiteral("SELECT CLOSE_SESSION('%1');").arg(id);
    }

    if (engine == AnalyticsDwDbaEngine::Teradata) {
        static const QRegularExpression kTeradataIdRe(QStringLiteral("^\\d+(?:[:.]\\d+)?$"));
        if (!kTeradataIdRe.match(id).hasMatch()) {
            throw std::runtime_error(
                trText(QStringLiteral("Teradata 会话 ID 必须为数字或 HostNo:SessionNo 格式")).toStdString());
        }
        return QStringLiteral("ABORT SESSION %1;").arg(id);
    }

    // Exasol requires positive integer session_id
    bool ok = false;
    const qint64 num = id.toLongLong(&ok);
    if (!ok || num <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("Exasol 会话 ID 必须为有效的正整数")).toStdString());
    }
    return QStringLiteral("KILL SESSION %1;").arg(num);
}

// ---------------------------------------------------------------------------
// 4. Statistics Maintenance & Redacted Export Wizard
// ---------------------------------------------------------------------------

QString buildAnalyticsDwDbaAnalyzeStatsSql(AnalyticsDwDbaEngine engine,
                                           const QString &schemaName,
                                           const QString &tableName,
                                           const QStringList &columns) {
    const QString db = schemaName.trimmed();
    const QString tbl = tableName.trimmed();
    if (!db.isEmpty())
        ensureValidSingleLine(db, trText(QStringLiteral("库/模式名")), false, kMaxIdentifierLength);
    if (!tbl.isEmpty())
        ensureValidSingleLine(tbl, trText(QStringLiteral("表名")), false, kMaxIdentifierLength);

    QStringList cleanCols;
    for (int i = 0; i < int(columns.size()); ++i) {
        const QString col = columns.at(i).trimmed();
        if (!col.isEmpty()) {
            ensureValidSingleLine(col, trText(QStringLiteral("列名")), false, kMaxIdentifierLength);
            cleanCols.append(col);
        }
    }

    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        return QStringLiteral("ANALYZE TABLE %1;")
            .arg(quoteAnalyticsDwDbaQualifiedName(engine, db, tbl));
    case AnalyticsDwDbaEngine::Vertica: {
        if (tbl.isEmpty())
            return QStringLiteral("SELECT ANALYZE_STATISTICS('');");
        QString target = db.isEmpty() ? tbl : QStringLiteral("%1.%2").arg(db, tbl);
        if (!cleanCols.isEmpty())
            target += QLatin1Char('.') + cleanCols.at(0);
        return QStringLiteral("SELECT ANALYZE_STATISTICS(%1);")
            .arg(quoteStandardSqlString(target, trText(QStringLiteral("统计目标"))));
    }
    case AnalyticsDwDbaEngine::Teradata: {
        const QString qName = quoteAnalyticsDwDbaQualifiedName(engine, db, tbl);
        if (cleanCols.isEmpty())
            return QStringLiteral("COLLECT STATISTICS ON %1;").arg(qName);
        QStringList quotedCols;
        for (int i = 0; i < int(cleanCols.size()); ++i)
            quotedCols.append(quoteAnalyticsDwDbaIdentifier(engine, cleanCols.at(i), trText(QStringLiteral("列名"))));
        return QStringLiteral("COLLECT STATISTICS COLUMN (%1) ON %2;")
            .arg(quotedCols.join(QStringLiteral(", ")), qName);
    }
    case AnalyticsDwDbaEngine::Exasol: {
        if (tbl.isEmpty()) {
            if (!db.isEmpty()) {
                return QStringLiteral("ANALYZE SCHEMA %1;")
                    .arg(quoteAnalyticsDwDbaIdentifier(engine, db, trText(QStringLiteral("模式名"))));
            }
            return QStringLiteral("ANALYZE DATABASE;");
        }
        const QString qName = quoteAnalyticsDwDbaQualifiedName(engine, db, tbl);
        if (cleanCols.isEmpty())
            return QStringLiteral("ANALYZE TABLE %1;").arg(qName);
        QStringList quotedCols;
        for (int i = 0; i < int(cleanCols.size()); ++i)
            quotedCols.append(quoteAnalyticsDwDbaIdentifier(engine, cleanCols.at(i), trText(QStringLiteral("列名"))));
        return QStringLiteral("ANALYZE TABLE %1 (%2);")
            .arg(qName, quotedCols.join(QStringLiteral(", ")));
    }
    }
    return {};
}

QString buildAnalyticsDwDbaExportSqlTemplate(AnalyticsDwDbaEngine engine,
                                             const AnalyticsDwDbaExportSpec &spec) {
    const QString qName = quoteAnalyticsDwDbaQualifiedName(engine, spec.schemaName, spec.tableName);
    const QString fmt = sanitizeExportFormat(spec.format);
    ensureSafeTargetPath(spec.targetPath);
    const QString safePath = redactAnalyticsDwDbaSecrets(spec.targetPath.trimmed());
    const QString safeUser = sanitizeCliToken(spec.user, QStringLiteral("<USER>"));

    switch (engine) {
    case AnalyticsDwDbaEngine::Databend: {
        const QString target = safePath.isEmpty() ? QStringLiteral("s3://<BUCKET>/<PREFIX>/") : safePath;
        const QString sql = QStringLiteral(
                                "COPY INTO %1\n"
                                "FROM (SELECT * FROM %2)\n"
                                "CONNECTION = (aws_key_id = '<ACCESS_KEY>', aws_secret_key = '<PASSWORD>')\n"
                                "FILE_FORMAT = (type = %3);")
                                .arg(quoteSqlString(target, trText(QStringLiteral("导出路径"))), qName, fmt);
        return redactAnalyticsDwDbaSecrets(sql);
    }
    case AnalyticsDwDbaEngine::Vertica: {
        const QString target = safePath.isEmpty() ? QStringLiteral("s3://<BUCKET>/<PREFIX>/") : safePath;
        if (fmt == QLatin1String("parquet")) {
            return QStringLiteral("EXPORT TO PARQUET(directory = %1)\nAS SELECT * FROM %2;")
                .arg(quoteStandardSqlString(target, trText(QStringLiteral("导出路径"))), qName);
        }
        return QStringLiteral("SELECT * FROM %1;")
            .arg(qName) + QLatin1Char('\n') +
               trText(QStringLiteral("-- 目标路径：%1（格式：%2，凭据已脱敏）")).arg(target, fmt);
    }
    case AnalyticsDwDbaEngine::Teradata: {
        const QString target = safePath.isEmpty() ? QStringLiteral("export.dat") : safePath;
        return trText(QStringLiteral("-- Teradata FastExport/TPT 脱敏导出模板（目标：%1，格式：%2）\n")).arg(target, fmt) +
               QStringLiteral("SELECT * FROM %1;").arg(qName);
    }
    case AnalyticsDwDbaEngine::Exasol: {
        const QString file = safePath.isEmpty() ? QStringLiteral("export.csv") : safePath;
        if (spec.remoteTarget) {
            return QStringLiteral(
                       "EXPORT %1 INTO CSV\n"
                       "AT '<REMOTE_URL>' USER '%2' IDENTIFIED BY '<PASSWORD>'\n"
                       "FILE %3 WITH COLUMN NAMES;")
                .arg(qName, safeUser, quoteStandardSqlString(file, trText(QStringLiteral("导出文件"))));
        }
        return QStringLiteral("EXPORT %1 INTO LOCAL CSV FILE %2 WITH COLUMN NAMES;")
            .arg(qName, quoteStandardSqlString(file, trText(QStringLiteral("导出文件"))));
    }
    }
    return {};
}

QString buildAnalyticsDwDbaExportCliTemplate(AnalyticsDwDbaEngine engine,
                                             const AnalyticsDwDbaExportSpec &spec) {
    const QString qName = quoteAnalyticsDwDbaQualifiedName(engine, spec.schemaName, spec.tableName);
    const QString fmt = sanitizeExportFormat(spec.format);
    ensureSafeTargetPath(spec.targetPath);
    const QString safeHost = sanitizeCliToken(spec.host, QStringLiteral("<HOST>"));
    const QString safeUser = sanitizeCliToken(spec.user, QStringLiteral("<USER>"));
    const QString safeDb = sanitizeCliToken(spec.database, QStringLiteral("<DATABASE>"));
    const QString safePath = sanitizeCliToken(spec.targetPath, QStringLiteral("export.") + fmt);
    const int safePort = spec.port > 0 ? spec.port : 0;

    switch (engine) {
    case AnalyticsDwDbaEngine::Databend: {
        const QString portStr = safePort > 0 ? QString::number(safePort) : QStringLiteral("8000");
        return redactAnalyticsDwDbaSecrets(
            QStringLiteral("bendsql --host %1 --port %2 --user %3 --password '<PASSWORD>' --database %4 --output %5 --query \"SELECT * FROM %6\"")
                .arg(safeHost, portStr, safeUser, safeDb, fmt, qName));
    }
    case AnalyticsDwDbaEngine::Vertica: {
        const QString portStr = safePort > 0 ? QString::number(safePort) : QStringLiteral("5433");
        return redactAnalyticsDwDbaSecrets(
            QStringLiteral("vsql -h %1 -p %2 -U %3 -w '<PASSWORD>' -d %4 -F ',' -At -c \"SELECT * FROM %5\" -o %6")
                .arg(safeHost, portStr, safeUser, safeDb, qName, safePath));
    }
    case AnalyticsDwDbaEngine::Teradata:
        return redactAnalyticsDwDbaSecrets(
            QStringLiteral(
                "bteq <<'EOF'\n"
                ".LOGON %1/%2,<PASSWORD>;\n"
                ".EXPORT REPORT FILE = %3;\n"
                "SELECT * FROM %4;\n"
                ".EXPORT RESET;\n"
                ".LOGOFF;\n"
                ".QUIT;\n"
                "EOF")
                .arg(safeHost, safeUser, safePath, qName));
    case AnalyticsDwDbaEngine::Exasol: {
        const QString portStr = safePort > 0 ? QString::number(safePort) : QStringLiteral("8563");
        return redactAnalyticsDwDbaSecrets(
            QStringLiteral("exaplus -c %1:%2 -u %3 -P '<PASSWORD>' -sql \"EXPORT %4 INTO LOCAL CSV FILE '%5' WITH COLUMN NAMES;\"")
                .arg(safeHost, portStr, safeUser, qName, safePath));
    }
    }
    return {};
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeAnalyticsDwDbaSql(const ConnectionProfile &profile,
                                     const QString &sql,
                                     const Cancellation &cancel,
                                     QueryLimits limits) {
    return runBoundedAnalyticsDwQuery(profile, sql, cancel, limits, nullptr);
}

QVector<AnalyticsDwDbaNodeInfo> fetchAnalyticsDwDbaNodes(const ConnectionProfile &profile,
                                                         int limit,
                                                         const Cancellation &cancel,
                                                         QString *errorOut) {
    const AnalyticsDwDbaEngine engine = analyticsDwDbaEngineForKind(profile.driver);
    const QueryResult res = runBoundedAnalyticsDwQuery(
        profile, buildAnalyticsDwDbaNodesSql(engine, limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseAnalyticsDwDbaNodes(engine, res);
}

QVector<AnalyticsDwDbaResourceInfo> fetchAnalyticsDwDbaResources(const ConnectionProfile &profile,
                                                                 const QString &filter,
                                                                 int limit,
                                                                 const Cancellation &cancel,
                                                                 QString *errorOut) {
    const AnalyticsDwDbaEngine engine = analyticsDwDbaEngineForKind(profile.driver);
    const QueryResult res = runBoundedAnalyticsDwQuery(
        profile, buildAnalyticsDwDbaResourcesSql(engine, filter, limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseAnalyticsDwDbaResources(engine, res);
}

QVector<AnalyticsDwDbaStorageInfo> fetchAnalyticsDwDbaStorage(const ConnectionProfile &profile,
                                                              const QString &schemaName,
                                                              const QString &tableName,
                                                              int limit,
                                                              const Cancellation &cancel,
                                                              QString *errorOut) {
    const AnalyticsDwDbaEngine engine = analyticsDwDbaEngineForKind(profile.driver);
    const QueryResult res = runBoundedAnalyticsDwQuery(
        profile, buildAnalyticsDwDbaStorageSql(engine, schemaName, tableName, limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseAnalyticsDwDbaStorage(engine, res);
}

QVector<AnalyticsDwDbaSessionInfo> fetchAnalyticsDwDbaSessions(const ConnectionProfile &profile,
                                                               double minThreshold,
                                                               int limit,
                                                               const Cancellation &cancel,
                                                               QString *errorOut) {
    const AnalyticsDwDbaEngine engine = analyticsDwDbaEngineForKind(profile.driver);
    const QueryResult res = runBoundedAnalyticsDwQuery(
        profile, buildAnalyticsDwDbaSessionsSql(engine, minThreshold, limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseAnalyticsDwDbaSessions(engine, res);
}

} // namespace quesail
