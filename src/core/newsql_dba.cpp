// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/newsql_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultDbaMaxRows = 200;
constexpr qint64 kDefaultDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultDbaMaxCellBytes = 32768;

QueryLimits defaultDbaLimits() {
    return QueryLimits{kDefaultDbaMaxRows, kDefaultDbaMaxBytes, kDefaultDbaMaxCellBytes};
}

int clampLimit(int limit, int minVal = 1, int maxVal = 500) {
    return std::max(minVal, std::min(limit, maxVal));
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

QString quotePgLiteral(const QString &value, const QString &label, bool allowNewlines = false) {
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString validateSafeShellValue(const QString &raw, const QString &label, bool required) {
    const QString trimmed = raw.trimmed();
    if (required && trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(trimmed, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    static const QRegularExpression forbidden(QStringLiteral("[;`$|&<>\\n\\r]"));
    if (forbidden.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含不安全的 Shell 元字符")).arg(label).toStdString());
    }
    return trimmed;
}

QString quoteShellArg(const QString &value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString validateBackupUri(const QString &rawUri, const QString &label) {
    const QString uri = rawUri.trimmed();
    ensureValidSingleLine(uri, label, true);
    if (uri.size() > 1024) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过限制")).arg(label).toStdString());
    }
    static const QStringList allowedSchemes = QStringList{
        QStringLiteral("s3://"),
        QStringLiteral("gs://"),
        QStringLiteral("azure://"),
        QStringLiteral("nodelocal://"),
        QStringLiteral("userfile://"),
        QStringLiteral("http://"),
        QStringLiteral("https://")
    };
    bool schemeOk = false;
    for (int i = 0; i < int(allowedSchemes.size()); ++i) {
        if (uri.startsWith(allowedSchemes.at(i), Qt::CaseInsensitive)) {
            schemeOk = true;
            break;
        }
    }
    if (!schemeOk) {
        throw std::runtime_error(
            trText(QStringLiteral("%1协议不受支持，仅允许 s3://、gs://、azure://、nodelocal://、userfile://、http:// 或 https://"))
                .arg(label)
                .toStdString());
    }
    return redactNewSqlSecrets(uri);
}

bool hasUnquotedSemicolon(const QString &sql) {
    bool inSingle = false;
    bool inDouble = false;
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
            if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"'))
                    ++i;
                else
                    inDouble = false;
            }
            continue;
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            ++i;
        } else if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
        } else if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('"')) {
            inDouble = true;
        } else if (ch == QLatin1Char(';')) {
            return true;
        }
    }
    return false;
}

int columnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &target = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).compare(target, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= int(row.size()))
        return {};
    return row.at(idx);
}

QString cellString(const QVector<QVariant> &row, int idx) {
    const QVariant v = cellAt(row, idx);
    return v.isNull() ? QString{} : v.toString();
}

qint64 cellInt64(const QVector<QVariant> &row, int idx) {
    const QVariant v = cellAt(row, idx);
    if (v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    const double d = v.toDouble(&ok);
    return ok ? static_cast<qint64>(d) : 0;
}

double cellDouble(const QVector<QVariant> &row, int idx) {
    const QVariant v = cellAt(row, idx);
    if (v.isNull())
        return 0.0;
    bool ok = false;
    const double d = v.toDouble(&ok);
    return ok ? d : 0.0;
}

bool cellBool(const QVector<QVariant> &row, int idx) {
    const QVariant v = cellAt(row, idx);
    if (v.isNull())
        return false;
    const QString s = v.toString().trimmed().toLower();
    if (s == QLatin1String("true") || s == QLatin1String("t") ||
        s == QLatin1String("1") || s == QLatin1String("yes")) {
        return true;
    }
    if (s == QLatin1String("false") || s == QLatin1String("f") ||
        s == QLatin1String("0") || s == QLatin1String("no")) {
        return false;
    }
    return v.toBool();
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Selection & Validation Helpers
// ---------------------------------------------------------------------------

NewSqlEngine resolveNewSqlEngine(DatabaseKind kind) {
    if (kind == DatabaseKind::YugabyteDb)
        return NewSqlEngine::YugabyteDb;
    return NewSqlEngine::CockroachDb;
}

bool isYugabyteEngine(DatabaseKind kind) {
    return kind == DatabaseKind::YugabyteDb;
}

QString newSqlEngineLabel(NewSqlEngine engine) {
    return engine == NewSqlEngine::YugabyteDb
               ? QStringLiteral("YugabyteDB")
               : QStringLiteral("CockroachDB");
}

QString quoteNewSqlIdentifier(const QString &identifier, const QString &label) {
    const QString effectiveLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = identifier.trimmed();
    ensureValidSingleLine(trimmed, effectiveLabel, true);
    if (trimmed.size() > 128) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度不能超过 128 个字符")).arg(effectiveLabel).toStdString());
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString quoteNewSqlQualifiedTable(const QString &schema, const QString &table) {
    const QString quotedTable = quoteNewSqlIdentifier(table, trText(QStringLiteral("表名")));
    if (schema.trimmed().isEmpty())
        return quotedTable;
    const QString quotedSchema = quoteNewSqlIdentifier(schema, trText(QStringLiteral("Schema 名")));
    return quotedSchema + QLatin1Char('.') + quotedTable;
}

QString redactNewSqlSecrets(const QString &text) {
    QString out = text;
    static const QRegularExpression kvSecretRe(
        QStringLiteral("((?:AWS_SECRET_ACCESS_KEY|AWS_ACCESS_KEY_ID|AWS_SESSION_TOKEN|"
                       "AZURE_ACCOUNT_KEY|AZURE_ACCOUNT_TOKEN|CREDENTIALS|AUTH|"
                       "PGPASSWORD|PASSWORD|SECRET)\\s*=\\s*)([^&\\s'\"]+)"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kvSecretRe, QStringLiteral("\\1<PASSWORD>"));

    static const QRegularExpression uriCredRe(
        QStringLiteral("(://[^:/\\s@]+:)([^@/\\s]+)(@)"));
    out.replace(uriCredRe, QStringLiteral("\\1<PASSWORD>\\3"));
    return out;
}

// ---------------------------------------------------------------------------
// 1. Cluster Nodes & Leases
// ---------------------------------------------------------------------------

QString buildCrdbNodeStatusSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT\n"
               "    ns.node_id,\n"
               "    ns.address,\n"
               "    COALESCE(gn.locality, '') AS locality,\n"
               "    COALESCE(ns.build_tag, '') AS build_tag,\n"
               "    COALESCE(gn.is_live, true) AS is_live,\n"
               "    COALESCE(CAST(ns.metrics->>'ranges' AS INT8), 0) AS ranges,\n"
               "    COALESCE(CAST(ns.metrics->>'leases.leader' AS INT8), 0) AS leases,\n"
               "    COALESCE(CAST(ns.metrics->>'capacity' AS INT8), 0) AS capacity_bytes,\n"
               "    COALESCE(CAST(ns.metrics->>'capacity.used' AS INT8), 0) AS used_bytes,\n"
               "    COALESCE(CAST(ns.metrics->>'capacity.available' AS INT8), 0) AS available_bytes,\n"
               "    COALESCE(CAST(ns.started_at AS STRING), '') AS started_at\n"
               "FROM crdb_internal.kv_node_status AS ns\n"
               "LEFT JOIN crdb_internal.gossip_nodes AS gn\n"
               "  ON gn.node_id = ns.node_id\n"
               "ORDER BY ns.node_id ASC\n"
               "LIMIT %1;")
        .arg(bounded);
}

QVector<CrdbNodeStatus> parseCrdbNodeStatus(const QueryResult &result) {
    const int iNodeId = columnIndex(result, QStringList{QStringLiteral("node_id")});
    const int iAddr = columnIndex(result, QStringList{QStringLiteral("address"), QStringLiteral("sql_address")});
    const int iLoc = columnIndex(result, QStringList{QStringLiteral("locality")});
    const int iBuild = columnIndex(result, QStringList{QStringLiteral("build_tag"), QStringLiteral("server_version")});
    const int iLive = columnIndex(result, QStringList{QStringLiteral("is_live"), QStringLiteral("live")});
    const int iRanges = columnIndex(result, QStringList{QStringLiteral("ranges")});
    const int iLeases = columnIndex(result, QStringList{QStringLiteral("leases"), QStringLiteral("leases_leader")});
    const int iCap = columnIndex(result, QStringList{QStringLiteral("capacity_bytes"), QStringLiteral("capacity")});
    const int iUsed = columnIndex(result, QStringList{QStringLiteral("used_bytes"), QStringLiteral("used")});
    const int iAvail = columnIndex(result, QStringList{QStringLiteral("available_bytes"), QStringLiteral("available")});
    const int iStart = columnIndex(result, QStringList{QStringLiteral("started_at")});

    QVector<CrdbNodeStatus> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        CrdbNodeStatus item;
        item.nodeId = cellInt64(row, iNodeId);
        item.address = cellString(row, iAddr);
        item.locality = cellString(row, iLoc);
        item.buildTag = cellString(row, iBuild);
        item.isLive = (iLive >= 0) ? cellBool(row, iLive) : false;
        item.ranges = cellInt64(row, iRanges);
        item.leases = cellInt64(row, iLeases);
        item.capacityBytes = cellInt64(row, iCap);
        item.usedBytes = cellInt64(row, iUsed);
        item.availableBytes = cellInt64(row, iAvail);
        item.startedAt = cellString(row, iStart);
        out.append(item);
    }
    return out;
}

QString buildYbServersSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT\n"
               "    s.host,\n"
               "    s.port,\n"
               "    s.num_connections,\n"
               "    s.node_type,\n"
               "    s.cloud,\n"
               "    s.region,\n"
               "    s.zone,\n"
               "    s.public_ip,\n"
               "    s.uuid\n"
               "FROM yb_servers() AS s\n"
               "ORDER BY s.cloud, s.region, s.zone, s.host, s.port\n"
               "LIMIT %1;")
        .arg(bounded);
}

QVector<YbServerInfo> parseYbServers(const QueryResult &result) {
    const int iHost = columnIndex(result, QStringList{QStringLiteral("host")});
    const int iPort = columnIndex(result, QStringList{QStringLiteral("port")});
    const int iConns = columnIndex(result, QStringList{QStringLiteral("num_connections")});
    const int iType = columnIndex(result, QStringList{QStringLiteral("node_type")});
    const int iCloud = columnIndex(result, QStringList{QStringLiteral("cloud")});
    const int iRegion = columnIndex(result, QStringList{QStringLiteral("region")});
    const int iZone = columnIndex(result, QStringList{QStringLiteral("zone")});
    const int iPublicIp = columnIndex(result, QStringList{QStringLiteral("public_ip")});
    const int iUuid = columnIndex(result, QStringList{QStringLiteral("uuid")});

    QVector<YbServerInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YbServerInfo item;
        item.host = cellString(row, iHost);
        item.port = cellInt64(row, iPort);
        item.numConnections = cellInt64(row, iConns);
        item.nodeType = cellString(row, iType);
        item.cloud = cellString(row, iCloud);
        item.region = cellString(row, iRegion);
        item.zone = cellString(row, iZone);
        item.publicIp = cellString(row, iPublicIp);
        item.uuid = cellString(row, iUuid);
        out.append(item);
    }
    return out;
}

QString buildYbActiveNodeConnectionsSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT\n"
               "    COALESCE(application_name, '') AS application_name,\n"
               "    COALESCE(datname, '') AS database_name,\n"
               "    COALESCE(usename, '') AS user_name,\n"
               "    COALESCE(state, '') AS state,\n"
               "    COUNT(*) AS connection_count\n"
               "FROM pg_stat_activity\n"
               "GROUP BY application_name, datname, usename, state\n"
               "ORDER BY connection_count DESC\n"
               "LIMIT %1;")
        .arg(bounded);
}

QVector<YbNodeConnectionSummary> parseYbActiveNodeConnections(const QueryResult &result) {
    const int iApp = columnIndex(result, QStringList{QStringLiteral("application_name")});
    const int iDb = columnIndex(result, QStringList{QStringLiteral("database_name"), QStringLiteral("datname")});
    const int iUser = columnIndex(result, QStringList{QStringLiteral("user_name"), QStringLiteral("usename")});
    const int iState = columnIndex(result, QStringList{QStringLiteral("state")});
    const int iCount = columnIndex(result, QStringList{QStringLiteral("connection_count"), QStringLiteral("count")});

    QVector<YbNodeConnectionSummary> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YbNodeConnectionSummary item;
        item.applicationName = cellString(row, iApp);
        item.databaseName = cellString(row, iDb);
        item.userName = cellString(row, iUser);
        item.state = cellString(row, iState);
        item.connectionCount = cellInt64(row, iCount);
        out.append(item);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Range / Tablet & Hotspots
// ---------------------------------------------------------------------------

QString buildCrdbShowRangesSql(const QString &schema, const QString &table) {
    const QString target = quoteNewSqlQualifiedTable(schema, table);
    return QStringLiteral("SHOW RANGES FROM TABLE %1;").arg(target);
}

QString buildCrdbRangesNoLeasesSql(const QString &dbName,
                                   const QString &tableName,
                                   int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    QStringList clauses;
    if (!dbName.trimmed().isEmpty()) {
        clauses.append(QStringLiteral("database_name = %1")
                           .arg(quotePgLiteral(dbName.trimmed(), trText(QStringLiteral("数据库名")))));
    }
    if (!tableName.trimmed().isEmpty()) {
        clauses.append(QStringLiteral("table_name = %1")
                           .arg(quotePgLiteral(tableName.trimmed(), trText(QStringLiteral("表名")))));
    }
    const QString whereSql = clauses.isEmpty()
                                 ? QString{}
                                 : QStringLiteral("\nWHERE %1").arg(clauses.join(QStringLiteral(" AND ")));
    return QStringLiteral(
               "SELECT\n"
               "    range_id,\n"
               "    COALESCE(database_name, '') AS database_name,\n"
               "    COALESCE(schema_name, '') AS schema_name,\n"
               "    COALESCE(table_name, '') AS table_name,\n"
               "    COALESCE(start_pretty, '') AS start_key,\n"
               "    COALESCE(end_pretty, '') AS end_key,\n"
               "    COALESCE(lease_holder, 0) AS lease_holder,\n"
               "    COALESCE(CAST(replicas AS STRING), '') AS replicas,\n"
               "    COALESCE(range_size_mb, 0) * 1024 * 1024 AS range_size_bytes\n"
               "FROM crdb_internal.ranges_no_leases%1\n"
               "ORDER BY range_size_mb DESC, range_id ASC\n"
               "LIMIT %2;")
        .arg(whereSql)
        .arg(bounded);
}

QVector<CrdbRangeInfo> parseCrdbRanges(const QueryResult &result) {
    const int iRangeId = columnIndex(result, QStringList{QStringLiteral("range_id")});
    const int iDb = columnIndex(result, QStringList{QStringLiteral("database_name")});
    const int iSchema = columnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int iTable = columnIndex(result, QStringList{QStringLiteral("table_name")});
    const int iStart = columnIndex(result, QStringList{QStringLiteral("start_key"), QStringLiteral("start_pretty")});
    const int iEnd = columnIndex(result, QStringList{QStringLiteral("end_key"), QStringLiteral("end_pretty")});
    const int iLease = columnIndex(result, QStringList{QStringLiteral("lease_holder")});
    const int iReplicas = columnIndex(result, QStringList{QStringLiteral("replicas")});
    const int iSize = columnIndex(result, QStringList{QStringLiteral("range_size_bytes"), QStringLiteral("range_size_mb")});

    const bool sizeInMb = (iSize >= 0 && result.columns.at(iSize).compare(
                                             QStringLiteral("range_size_mb"), Qt::CaseInsensitive) == 0);

    QVector<CrdbRangeInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        CrdbRangeInfo item;
        item.rangeId = cellInt64(row, iRangeId);
        item.databaseName = cellString(row, iDb);
        item.schemaName = cellString(row, iSchema);
        item.tableName = cellString(row, iTable);
        item.startKey = cellString(row, iStart);
        item.endKey = cellString(row, iEnd);
        item.leaseHolder = cellInt64(row, iLease);
        item.replicas = cellString(row, iReplicas);
        const qint64 rawSize = cellInt64(row, iSize);
        item.rangeSizeBytes = sizeInMb ? (rawSize * 1024 * 1024) : rawSize;
        out.append(item);
    }
    return out;
}

QString buildCrdbHotRangesSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT\n"
               "    node_id,\n"
               "    store_id,\n"
               "    range_id,\n"
               "    COALESCE(database_name, '') AS database_name,\n"
               "    COALESCE(table_name, '') AS table_name,\n"
               "    COALESCE(index_name, '') AS index_name,\n"
               "    COALESCE(qps, 0.0) AS qps,\n"
               "    COALESCE(written_bytes_per_sec, 0.0) AS written_bytes_per_sec,\n"
               "    COALESCE(read_bytes_per_sec, 0.0) AS read_bytes_per_sec\n"
               "FROM crdb_internal.hot_ranges\n"
               "ORDER BY qps DESC\n"
               "LIMIT %1;")
        .arg(bounded);
}

QVector<CrdbHotRangeInfo> parseCrdbHotRanges(const QueryResult &result) {
    const int iNode = columnIndex(result, QStringList{QStringLiteral("node_id")});
    const int iStore = columnIndex(result, QStringList{QStringLiteral("store_id")});
    const int iRange = columnIndex(result, QStringList{QStringLiteral("range_id")});
    const int iDb = columnIndex(result, QStringList{QStringLiteral("database_name")});
    const int iTable = columnIndex(result, QStringList{QStringLiteral("table_name")});
    const int iIndex = columnIndex(result, QStringList{QStringLiteral("index_name")});
    const int iQps = columnIndex(result, QStringList{QStringLiteral("qps")});
    const int iWrite = columnIndex(result, QStringList{QStringLiteral("written_bytes_per_sec")});
    const int iRead = columnIndex(result, QStringList{QStringLiteral("read_bytes_per_sec")});

    QVector<CrdbHotRangeInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        CrdbHotRangeInfo item;
        item.nodeId = cellInt64(row, iNode);
        item.storeId = cellInt64(row, iStore);
        item.rangeId = cellInt64(row, iRange);
        item.databaseName = cellString(row, iDb);
        item.tableName = cellString(row, iTable);
        item.indexName = cellString(row, iIndex);
        item.qps = cellDouble(row, iQps);
        item.writtenBytesPerSec = cellDouble(row, iWrite);
        item.readBytesPerSec = cellDouble(row, iRead);
        out.append(item);
    }
    return out;
}

QString buildYbTableStatsAndPropertiesSql(const QString &schemaFilter, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    QString whereSql;
    if (!schemaFilter.trimmed().isEmpty()) {
        whereSql = QStringLiteral("\nWHERE st.schemaname = %1")
                       .arg(quotePgLiteral(schemaFilter.trimmed(), trText(QStringLiteral("Schema 名"))));
    }
    return QStringLiteral(
               "SELECT\n"
               "    st.schemaname AS schema_name,\n"
               "    st.relname AS table_name,\n"
               "    COALESCE(st.seq_scan, 0) AS seq_scan,\n"
               "    COALESCE(st.idx_scan, 0) AS idx_scan,\n"
               "    COALESCE(st.n_tup_ins, 0) AS n_tup_ins,\n"
               "    COALESCE(st.n_tup_upd, 0) AS n_tup_upd,\n"
               "    COALESCE(st.n_tup_del, 0) AS n_tup_del,\n"
               "    COALESCE(st.n_live_tup, 0) AS n_live_tup,\n"
               "    COALESCE(tp.num_tablets, 0) AS num_tablets,\n"
               "    CASE WHEN COALESCE(tp.is_colocated, false) THEN 'colocated' ELSE 'sharded' END AS colocation_info\n"
               "FROM pg_stat_user_tables AS st\n"
               "LEFT JOIN LATERAL yb_table_properties(st.relid) AS tp ON true%1\n"
               "ORDER BY (COALESCE(st.seq_scan, 0) + COALESCE(st.idx_scan, 0)) DESC, st.relname ASC\n"
               "LIMIT %2;")
        .arg(whereSql)
        .arg(bounded);
}

QVector<YbTableTabletInfo> parseYbTableTabletStats(const QueryResult &result) {
    const int iSchema = columnIndex(result, QStringList{QStringLiteral("schema_name"), QStringLiteral("schemaname")});
    const int iTable = columnIndex(result, QStringList{QStringLiteral("table_name"), QStringLiteral("relname")});
    const int iSeq = columnIndex(result, QStringList{QStringLiteral("seq_scan")});
    const int iIdx = columnIndex(result, QStringList{QStringLiteral("idx_scan")});
    const int iIns = columnIndex(result, QStringList{QStringLiteral("n_tup_ins")});
    const int iUpd = columnIndex(result, QStringList{QStringLiteral("n_tup_upd")});
    const int iDel = columnIndex(result, QStringList{QStringLiteral("n_tup_del")});
    const int iLive = columnIndex(result, QStringList{QStringLiteral("n_live_tup")});
    const int iTablets = columnIndex(result, QStringList{QStringLiteral("num_tablets")});
    const int iColoc = columnIndex(result, QStringList{QStringLiteral("colocation_info"), QStringLiteral("is_colocated")});

    QVector<YbTableTabletInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YbTableTabletInfo item;
        item.schemaName = cellString(row, iSchema);
        item.tableName = cellString(row, iTable);
        item.seqScan = cellInt64(row, iSeq);
        item.idxScan = cellInt64(row, iIdx);
        item.nTupIns = cellInt64(row, iIns);
        item.nTupUpd = cellInt64(row, iUpd);
        item.nTupDel = cellInt64(row, iDel);
        item.nLiveTup = cellInt64(row, iLive);
        item.numTablets = cellInt64(row, iTablets);
        item.colocationInfo = cellString(row, iColoc);
        out.append(item);
    }
    return out;
}

QString buildYbSplitTabletsSql(const QString &schema,
                               const QString &table,
                               int tabletCount,
                               const QString &primaryKeyDef) {
    if (tabletCount < 1 || tabletCount > 1024) {
        throw std::runtime_error(
            trText(QStringLiteral("Tablet 数量必须在 1 到 1024 之间")).toStdString());
    }
    const QString qualified = quoteNewSqlQualifiedTable(schema, table);
    QString pkColumn = primaryKeyDef.trimmed();
    if (pkColumn.isEmpty()) {
        pkColumn = QStringLiteral("id BIGINT PRIMARY KEY");
    } else {
        ensureValidSingleLine(pkColumn, trText(QStringLiteral("主键列定义")), true);
        if (hasUnquotedSemicolon(pkColumn)) {
            throw std::runtime_error(
                trText(QStringLiteral("主键列定义不允许包含未转义的分号")).toStdString());
        }
    }
    return trText(QStringLiteral("-- 提示：YugabyteDB 仅支持在 CREATE TABLE 时指定 SPLIT INTO %1 TABLETS\n"
                                 "CREATE TABLE %2 (\n"
                                 "    %3\n"
                                 ") SPLIT INTO %1 TABLETS;"))
        .arg(tabletCount)
        .arg(qualified, pkColumn);
}

// ---------------------------------------------------------------------------
// 3. Slow SQL & Transaction Contention
// ---------------------------------------------------------------------------

QString buildCrdbNodeStatementStatsSql(const QString &appFilter, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    QString whereSql;
    if (!appFilter.trimmed().isEmpty()) {
        whereSql = QStringLiteral("\nWHERE app_name = %1")
                       .arg(quotePgLiteral(appFilter.trimmed(), trText(QStringLiteral("应用名"))));
    }
    return QStringLiteral(
               "SELECT\n"
               "    COALESCE(metadata->>'key', '') AS key,\n"
               "    COALESCE(metadata->>'query', '') AS query,\n"
               "    COALESCE(app_name, '') AS app_name,\n"
               "    COALESCE(CAST(statistics->'statistics'->>'cnt' AS INT8), 0) AS exec_count,\n"
               "    COALESCE(CAST(statistics->'statistics'->'serviceLat'->>'mean' AS FLOAT8), 0.0) * 1000.0 AS avg_latency_ms,\n"
               "    COALESCE(CAST(statistics->'statistics'->'serviceLat'->>'max' AS FLOAT8), 0.0) * 1000.0 AS max_latency_ms,\n"
               "    COALESCE(CAST(statistics->'statistics'->'rows'->>'mean' AS FLOAT8), 0.0) * COALESCE(CAST(statistics->'statistics'->>'cnt' AS FLOAT8), 0.0) AS rows_count,\n"
               "    COALESCE(CAST(statistics->'statistics'->'contentionTime'->>'mean' AS FLOAT8), 0.0) * 1000.0 AS contention_ms,\n"
               "    COALESCE(CAST(statistics->'statistics'->'maxMemUsage'->>'mean' AS INT8), 0) AS max_mem_bytes\n"
               "FROM crdb_internal.node_statement_statistics%1\n"
               "ORDER BY avg_latency_ms DESC\n"
               "LIMIT %2;")
        .arg(whereSql)
        .arg(bounded);
}

QVector<CrdbStatementStat> parseCrdbStatementStats(const QueryResult &result) {
    const int iKey = columnIndex(result, QStringList{QStringLiteral("key"), QStringLiteral("fingerprint_id")});
    const int iQuery = columnIndex(result, QStringList{QStringLiteral("query")});
    const int iApp = columnIndex(result, QStringList{QStringLiteral("app_name"), QStringLiteral("application_name")});
    const int iCnt = columnIndex(result, QStringList{QStringLiteral("exec_count"), QStringLiteral("cnt"), QStringLiteral("count")});
    const int iAvg = columnIndex(result, QStringList{QStringLiteral("avg_latency_ms")});
    const int iMax = columnIndex(result, QStringList{QStringLiteral("max_latency_ms")});
    const int iRows = columnIndex(result, QStringList{QStringLiteral("rows_count"), QStringLiteral("rows")});
    const int iCont = columnIndex(result, QStringList{QStringLiteral("contention_ms")});
    const int iMem = columnIndex(result, QStringList{QStringLiteral("max_mem_bytes")});

    QVector<CrdbStatementStat> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        CrdbStatementStat item;
        item.key = cellString(row, iKey);
        item.query = cellString(row, iQuery);
        item.appName = cellString(row, iApp);
        item.execCount = cellInt64(row, iCnt);
        item.avgLatencyMs = cellDouble(row, iAvg);
        item.maxLatencyMs = cellDouble(row, iMax);
        item.rowsCount = cellInt64(row, iRows);
        item.contentionMs = cellDouble(row, iCont);
        item.maxMemBytes = cellInt64(row, iMem);
        out.append(item);
    }
    return out;
}

QString buildCrdbShowClusterQueriesSql() {
    return QStringLiteral("SHOW CLUSTER QUERIES;");
}

QVector<CrdbClusterQuery> parseCrdbClusterQueries(const QueryResult &result) {
    const int iId = columnIndex(result, QStringList{QStringLiteral("query_id")});
    const int iNode = columnIndex(result, QStringList{QStringLiteral("node_id")});
    const int iUser = columnIndex(result, QStringList{QStringLiteral("user_name")});
    const int iApp = columnIndex(result, QStringList{QStringLiteral("application_name")});
    const int iStart = columnIndex(result, QStringList{QStringLiteral("start"), QStringLiteral("start_time")});
    const int iQuery = columnIndex(result, QStringList{QStringLiteral("query")});
    const int iPhase = columnIndex(result, QStringList{QStringLiteral("phase")});

    QVector<CrdbClusterQuery> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        CrdbClusterQuery item;
        item.queryId = cellString(row, iId);
        item.nodeId = cellInt64(row, iNode);
        item.userName = cellString(row, iUser);
        item.applicationName = cellString(row, iApp);
        item.startTime = cellString(row, iStart);
        item.query = cellString(row, iQuery);
        item.phase = cellString(row, iPhase);
        out.append(item);
    }
    return out;
}

QString buildCrdbCancelQuerySql(const QString &queryId) {
    const QString trimmed = queryId.trimmed();
    ensureValidSingleLine(trimmed, trText(QStringLiteral("查询 ID")), true);
    static const QRegularExpression validIdRe(QStringLiteral("^[A-Za-z0-9_-]{1,128}$"));
    if (!validIdRe.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("查询 ID 格式无效，仅允许字母、数字、下划线和连字符")).toStdString());
    }
    return QStringLiteral("CANCEL QUERY '%1';").arg(trimmed);
}

QString buildYbStatStatementsSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT\n"
               "    CAST(queryid AS TEXT) AS query_id,\n"
               "    query,\n"
               "    calls,\n"
               "    COALESCE(total_exec_time, 0.0) AS total_exec_time_ms,\n"
               "    COALESCE(mean_exec_time, 0.0) AS mean_exec_time_ms,\n"
               "    COALESCE(max_exec_time, 0.0) AS max_exec_time_ms,\n"
               "    rows\n"
               "FROM pg_stat_statements\n"
               "ORDER BY mean_exec_time DESC\n"
               "LIMIT %1;")
        .arg(bounded);
}

QVector<YbStatementStat> parseYbStatStatements(const QueryResult &result) {
    const int iId = columnIndex(result, QStringList{QStringLiteral("query_id"), QStringLiteral("queryid")});
    const int iQuery = columnIndex(result, QStringList{QStringLiteral("query")});
    const int iCalls = columnIndex(result, QStringList{QStringLiteral("calls")});
    const int iTotal = columnIndex(result, QStringList{QStringLiteral("total_exec_time_ms"), QStringLiteral("total_exec_time"), QStringLiteral("total_time")});
    const int iMean = columnIndex(result, QStringList{QStringLiteral("mean_exec_time_ms"), QStringLiteral("mean_exec_time"), QStringLiteral("mean_time")});
    const int iMax = columnIndex(result, QStringList{QStringLiteral("max_exec_time_ms"), QStringLiteral("max_exec_time"), QStringLiteral("max_time")});
    const int iRows = columnIndex(result, QStringList{QStringLiteral("rows")});

    QVector<YbStatementStat> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YbStatementStat item;
        item.queryId = cellString(row, iId);
        item.query = cellString(row, iQuery);
        item.calls = cellInt64(row, iCalls);
        item.totalExecTimeMs = cellDouble(row, iTotal);
        item.meanExecTimeMs = cellDouble(row, iMean);
        item.maxExecTimeMs = cellDouble(row, iMax);
        item.rows = cellInt64(row, iRows);
        out.append(item);
    }
    return out;
}

QString buildYbLockWaitChainSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT\n"
               "    bl.pid AS blocked_pid,\n"
               "    COALESCE(ba.usename, '') AS blocked_user,\n"
               "    COALESCE(ba.query, '') AS blocked_query,\n"
               "    kl.pid AS blocking_pid,\n"
               "    COALESCE(ka.usename, '') AS blocking_user,\n"
               "    COALESCE(ka.query, '') AS blocking_query,\n"
               "    bl.locktype AS lock_type,\n"
               "    bl.mode AS mode\n"
               "FROM pg_catalog.pg_locks AS bl\n"
               "JOIN pg_catalog.pg_stat_activity AS ba ON ba.pid = bl.pid\n"
               "JOIN pg_catalog.pg_locks AS kl\n"
               "  ON kl.transactionid = bl.transactionid\n"
               " AND kl.pid <> bl.pid\n"
               "JOIN pg_catalog.pg_stat_activity AS ka ON ka.pid = kl.pid\n"
               "WHERE NOT bl.granted\n"
               "ORDER BY bl.pid ASC\n"
               "LIMIT %1;")
        .arg(bounded);
}

QVector<YbLockWaitInfo> parseYbLockWaitChain(const QueryResult &result) {
    const int iBlockedPid = columnIndex(result, QStringList{QStringLiteral("blocked_pid")});
    const int iBlockedUser = columnIndex(result, QStringList{QStringLiteral("blocked_user")});
    const int iBlockedQuery = columnIndex(result, QStringList{QStringLiteral("blocked_query")});
    const int iBlockingPid = columnIndex(result, QStringList{QStringLiteral("blocking_pid")});
    const int iBlockingUser = columnIndex(result, QStringList{QStringLiteral("blocking_user")});
    const int iBlockingQuery = columnIndex(result, QStringList{QStringLiteral("blocking_query")});
    const int iType = columnIndex(result, QStringList{QStringLiteral("lock_type"), QStringLiteral("locktype")});
    const int iMode = columnIndex(result, QStringList{QStringLiteral("mode")});

    QVector<YbLockWaitInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YbLockWaitInfo item;
        item.blockedPid = cellInt64(row, iBlockedPid);
        item.blockedUser = cellString(row, iBlockedUser);
        item.blockedQuery = cellString(row, iBlockedQuery);
        item.blockingPid = cellInt64(row, iBlockingPid);
        item.blockingUser = cellString(row, iBlockingUser);
        item.blockingQuery = cellString(row, iBlockingQuery);
        item.lockType = cellString(row, iType);
        item.mode = cellString(row, iMode);
        out.append(item);
    }
    return out;
}

QString buildYbTerminateBackendSql(qint64 pid) {
    if (pid <= 0 || pid > 2147483647LL) {
        throw std::runtime_error(
            trText(QStringLiteral("进程 PID 必须为有效的正整数")).toStdString());
    }
    return QStringLiteral("SELECT pg_terminate_backend(%1);").arg(pid);
}

// ---------------------------------------------------------------------------
// 4. Cluster Settings & Backup Wizard
// ---------------------------------------------------------------------------

QString buildCrdbClusterSettingsSql(const QString &filter) {
    const QString trimmed = filter.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("SHOW CLUSTER SETTINGS;");
    const QString pattern = quotePgLiteral(
        QLatin1Char('%') + trimmed + QLatin1Char('%'),
        trText(QStringLiteral("参数过滤关键字")));
    return QStringLiteral(
               "SELECT variable, value, setting_type, description\n"
               "FROM [SHOW ALL CLUSTER SETTINGS]\n"
               "WHERE variable ILIKE %1\n"
               "ORDER BY variable ASC\n"
               "LIMIT 200;")
        .arg(pattern);
}

QString buildYbKeySettingsSql(const QString &filter, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    const QString trimmed = filter.trimmed();
    QString whereSql;
    if (trimmed.isEmpty()) {
        whereSql = QStringLiteral(
            "WHERE name LIKE 'yb_%'\n"
            "   OR name IN ('work_mem', 'max_connections', 'statement_timeout',\n"
            "               'idle_in_transaction_session_timeout', 'deadlock_timeout',\n"
            "               'lock_timeout', 'log_min_duration_statement',\n"
            "               'default_transaction_isolation')");
    } else {
        whereSql = QStringLiteral("WHERE name ILIKE %1")
                       .arg(quotePgLiteral(QLatin1Char('%') + trimmed + QLatin1Char('%'),
                                           trText(QStringLiteral("参数过滤关键字"))));
    }
    return QStringLiteral(
               "SELECT\n"
               "    name AS variable,\n"
               "    setting AS value,\n"
               "    vartype AS setting_type,\n"
               "    COALESCE(short_desc, '') AS description\n"
               "FROM pg_settings\n"
               "%1\n"
               "ORDER BY name ASC\n"
               "LIMIT %2;")
        .arg(whereSql)
        .arg(bounded);
}

QVector<NewSqlSettingItem> parseNewSqlSettings(const QueryResult &result) {
    const int iVar = columnIndex(result, QStringList{QStringLiteral("variable"), QStringLiteral("name")});
    const int iVal = columnIndex(result, QStringList{QStringLiteral("value"), QStringLiteral("setting")});
    const int iType = columnIndex(result, QStringList{QStringLiteral("setting_type"), QStringLiteral("vartype"), QStringLiteral("type")});
    const int iDesc = columnIndex(result, QStringList{QStringLiteral("description"), QStringLiteral("short_desc")});

    QVector<NewSqlSettingItem> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        NewSqlSettingItem item;
        item.variable = cellString(row, iVar);
        item.value = cellString(row, iVal);
        item.settingType = cellString(row, iType);
        item.description = cellString(row, iDesc);
        out.append(item);
    }
    return out;
}

QString buildCrdbBackupSql(const QString &database,
                           const QString &destinationUri,
                           bool withRevisionHistory) {
    const QString dbIdent = quoteNewSqlIdentifier(database, trText(QStringLiteral("数据库名")));
    const QString safeUri = validateBackupUri(destinationUri, trText(QStringLiteral("备份目标 URI")));
    const QString quotedUri = quotePgLiteral(safeUri, trText(QStringLiteral("备份目标 URI")));
    const QString options = withRevisionHistory
                                ? QStringLiteral(" WITH revision_history")
                                : QString{};
    return QStringLiteral("BACKUP DATABASE %1 INTO %2%3;")
        .arg(dbIdent, quotedUri, options);
}

QString buildCrdbRestoreSql(const QString &database, const QString &sourceUri) {
    const QString dbIdent = quoteNewSqlIdentifier(database, trText(QStringLiteral("数据库名")));
    const QString safeUri = validateBackupUri(sourceUri, trText(QStringLiteral("恢复源 URI")));
    const QString quotedUri = quotePgLiteral(safeUri, trText(QStringLiteral("恢复源 URI")));
    return QStringLiteral("RESTORE DATABASE %1 FROM LATEST IN %2;")
        .arg(dbIdent, quotedUri);
}

QString buildYbDumpCommand(const ConnectionProfile &profile,
                           const QString &database,
                           const QString &outputFile) {
    const QString host = validateSafeShellValue(
        profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host,
        trText(QStringLiteral("主机地址")), true);
    const int port = (profile.port > 0 && profile.port <= 65535) ? profile.port : 5433;
    const QString user = validateSafeShellValue(
        profile.user.trimmed().isEmpty() ? QStringLiteral("yugabyte") : profile.user,
        trText(QStringLiteral("用户名")), true);
    const QString db = validateSafeShellValue(database, trText(QStringLiteral("数据库名")), true);
    const QString outFile = validateSafeShellValue(outputFile, trText(QStringLiteral("输出文件路径")), true);

    return QStringLiteral("PGPASSWORD='<PASSWORD>' ysql_dump -h %1 -p %2 -U %3 -d %4 -F p -f %5")
        .arg(quoteShellArg(host))
        .arg(port)
        .arg(quoteShellArg(user), quoteShellArg(db), quoteShellArg(outFile));
}

QString buildYbAdminBackupCommand(const QString &masterAddresses,
                                  const QString &ybNamespace,
                                  const QString &backupDir) {
    const QString masters = validateSafeShellValue(
        masterAddresses, trText(QStringLiteral("Master 地址列表")), true);
    const QString ns = validateSafeShellValue(
        ybNamespace, trText(QStringLiteral("命名空间 / 数据库名")), true);
    const QString dir = validateSafeShellValue(
        backupDir, trText(QStringLiteral("备份目录")), true);

    return QStringLiteral(
               "yb-admin --master_addresses %1 create_snapshot %2\n"
               "yb-admin --master_addresses %1 export_snapshot '<SNAPSHOT_ID>' %3")
        .arg(quoteShellArg(masters), quoteShellArg(QStringLiteral("ysql.") + ns), quoteShellArg(dir));
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeNewSqlDbaSql(const ConnectionProfile &profile,
                                const QString &sql,
                                const Cancellation &cancel,
                                QueryLimits limits) {
    QueryResult res;
    if (cancel && cancel->load()) {
        res.cancelled = true;
        return res;
    }
    const Cancellation token = cancel ? cancel : cancellation();
    try {
        std::unique_ptr<Database> db = connectDatabase(profile);
        if (!db) {
            res.error = trText(QStringLiteral("无法建立数据库连接"));
            return res;
        }
        if (token->load()) {
            res.cancelled = true;
            return res;
        }
        return db->execute(sql, limits, token);
    } catch (const std::exception &e) {
        if (token->load()) {
            res.cancelled = true;
        } else {
            res.error = QString::fromUtf8(e.what());
        }
        return res;
    } catch (...) {
        if (token->load()) {
            res.cancelled = true;
        } else {
            res.error = trText(QStringLiteral("执行数据库诊断查询时发生未知错误"));
        }
        return res;
    }
}

QVector<CrdbNodeStatus> fetchCrdbNodeStatus(const ConnectionProfile &profile,
                                            const Cancellation &cancel,
                                            QString *errorOut) {
    const QueryResult res = executeNewSqlDbaSql(profile, buildCrdbNodeStatusSql(), cancel, defaultDbaLimits());
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseCrdbNodeStatus(res);
}

QVector<YbServerInfo> fetchYbServers(const ConnectionProfile &profile,
                                     const Cancellation &cancel,
                                     QString *errorOut) {
    const QueryResult res = executeNewSqlDbaSql(profile, buildYbServersSql(), cancel, defaultDbaLimits());
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseYbServers(res);
}

QVector<YbNodeConnectionSummary> fetchYbActiveNodeConnections(const ConnectionProfile &profile,
                                                              const Cancellation &cancel,
                                                              QString *errorOut) {
    const QueryResult res = executeNewSqlDbaSql(
        profile, buildYbActiveNodeConnectionsSql(), cancel, defaultDbaLimits());
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseYbActiveNodeConnections(res);
}

QVector<CrdbRangeInfo> fetchCrdbRangesNoLeases(const ConnectionProfile &profile,
                                               const QString &dbName,
                                               const QString &tableName,
                                               int limit,
                                               const Cancellation &cancel,
                                               QString *errorOut) {
    QueryLimits limits = defaultDbaLimits();
    limits.maxRows = std::max(limits.maxRows, clampLimit(limit, 1, 500));
    const QueryResult res = executeNewSqlDbaSql(
        profile, buildCrdbRangesNoLeasesSql(dbName, tableName, limit), cancel, limits);
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseCrdbRanges(res);
}

QVector<CrdbHotRangeInfo> fetchCrdbHotRanges(const ConnectionProfile &profile,
                                             int limit,
                                             const Cancellation &cancel,
                                             QString *errorOut) {
    QueryLimits limits = defaultDbaLimits();
    limits.maxRows = std::max(limits.maxRows, clampLimit(limit, 1, 500));
    const QueryResult res = executeNewSqlDbaSql(
        profile, buildCrdbHotRangesSql(limit), cancel, limits);
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseCrdbHotRanges(res);
}

QVector<YbTableTabletInfo> fetchYbTableTabletStats(const ConnectionProfile &profile,
                                                   const QString &schemaFilter,
                                                   int limit,
                                                   const Cancellation &cancel,
                                                   QString *errorOut) {
    QueryLimits limits = defaultDbaLimits();
    limits.maxRows = std::max(limits.maxRows, clampLimit(limit, 1, 500));
    const QueryResult res = executeNewSqlDbaSql(
        profile, buildYbTableStatsAndPropertiesSql(schemaFilter, limit), cancel, limits);
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseYbTableTabletStats(res);
}

QVector<CrdbStatementStat> fetchCrdbStatementStats(const ConnectionProfile &profile,
                                                   const QString &appFilter,
                                                   int limit,
                                                   const Cancellation &cancel,
                                                   QString *errorOut) {
    QueryLimits limits = defaultDbaLimits();
    limits.maxRows = std::max(limits.maxRows, clampLimit(limit, 1, 500));
    const QueryResult res = executeNewSqlDbaSql(
        profile, buildCrdbNodeStatementStatsSql(appFilter, limit), cancel, limits);
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseCrdbStatementStats(res);
}

QVector<CrdbClusterQuery> fetchCrdbClusterQueries(const ConnectionProfile &profile,
                                                  const Cancellation &cancel,
                                                  QString *errorOut) {
    const QueryResult res = executeNewSqlDbaSql(
        profile, buildCrdbShowClusterQueriesSql(), cancel, defaultDbaLimits());
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseCrdbClusterQueries(res);
}

QVector<YbStatementStat> fetchYbStatStatements(const ConnectionProfile &profile,
                                               int limit,
                                               const Cancellation &cancel,
                                               QString *errorOut) {
    QueryLimits limits = defaultDbaLimits();
    limits.maxRows = std::max(limits.maxRows, clampLimit(limit, 1, 500));
    const QueryResult res = executeNewSqlDbaSql(
        profile, buildYbStatStatementsSql(limit), cancel, limits);
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseYbStatStatements(res);
}

QVector<YbLockWaitInfo> fetchYbLockWaitChain(const ConnectionProfile &profile,
                                             int limit,
                                             const Cancellation &cancel,
                                             QString *errorOut) {
    QueryLimits limits = defaultDbaLimits();
    limits.maxRows = std::max(limits.maxRows, clampLimit(limit, 1, 500));
    const QueryResult res = executeNewSqlDbaSql(
        profile, buildYbLockWaitChainSql(limit), cancel, limits);
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseYbLockWaitChain(res);
}

QVector<NewSqlSettingItem> fetchNewSqlSettings(const ConnectionProfile &profile,
                                               const QString &filter,
                                               const Cancellation &cancel,
                                               QString *errorOut) {
    const QString sql = isYugabyteEngine(profile.driver)
                            ? buildYbKeySettingsSql(filter, 200)
                            : buildCrdbClusterSettingsSql(filter);
    const QueryResult res = executeNewSqlDbaSql(profile, sql, cancel, defaultDbaLimits());
    if (errorOut)
        *errorOut = res.error;
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parseNewSqlSettings(res);
}

} // namespace quesail
