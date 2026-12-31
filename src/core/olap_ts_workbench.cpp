#include "quesail/olap_ts_workbench.hpp"

#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/olap_workbench.hpp"

#include <QDateTime>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail {
namespace {

QString escapeSqlString(QString text) {
    text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return text;
}

QString sqlStringLiteral(const QString &text) {
    return QLatin1Char('\'') + escapeSqlString(text) + QLatin1Char('\'');
}

QString applyClickHouseSafeSettings(const QString &sql) {
    QString out = ensureClickHouseCatalogSafeSettings(sql);
    if (!out.isEmpty() && !out.contains(QLatin1String("join_use_nulls"), Qt::CaseInsensitive))
        out += QStringLiteral(" SETTINGS join_use_nulls = 0");
    return out;
}

int colIndex(const QueryResult &result, const QString &name) {
    for (int i = 0; i < result.columns.size(); ++i) {
        if (result.columns.at(i).compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

int colIndexAny(const QueryResult &result, const QStringList &names) {
    for (const QString &name : names) {
        const int idx = colIndex(result, name);
        if (idx >= 0)
            return idx;
    }
    return -1;
}

QString cellStr(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= row.size())
        return QString();
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return QString();
    return v.toString().trimmed();
}

qint64 cellInt64(const QVector<QVariant> &row, int idx, qint64 fallback = 0) {
    if (idx < 0 || idx >= row.size())
        return fallback;
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 val = v.toLongLong(&ok);
    if (ok)
        return val;
    const double dval = v.toString().trimmed().toDouble(&ok);
    if (ok && std::isfinite(dval))
        return static_cast<qint64>(std::llround(dval));
    return fallback;
}

double cellDouble(const QVector<QVariant> &row, int idx, double fallback = 0.0) {
    if (idx < 0 || idx >= row.size())
        return fallback;
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const double val = v.toDouble(&ok);
    if (ok && std::isfinite(val))
        return val;
    const double parsed = v.toString().trimmed().toDouble(&ok);
    if (ok && std::isfinite(parsed))
        return parsed;
    return fallback;
}

bool cellBool(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= row.size())
        return false;
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    const QString s = v.toString().trimmed().toLower();
    return s == QLatin1String("1") || s == QLatin1String("true") || s == QLatin1String("yes");
}

double parsePercentNumber(const QString &raw) {
    QString s = raw.trimmed();
    if (s.endsWith(QLatin1Char('%')))
        s.chop(1);
    const int slash = s.indexOf(QLatin1Char('/'));
    if (slash > 0) {
        bool okA = false, okB = false;
        const double a = s.left(slash).trimmed().toDouble(&okA);
        const double b = s.mid(slash + 1).trimmed().toDouble(&okB);
        if (okA && okB && b > 0.0)
            return qBound(0.0, (a / b) * 100.0, 100.0);
    }
    static const QRegularExpression numRe(QStringLiteral("([0-9]+(?:\\.[0-9]+)?)"));
    const auto m = numRe.match(s);
    if (m.hasMatch()) {
        bool ok = false;
        const double val = m.captured(1).toDouble(&ok);
        if (ok && std::isfinite(val))
            return qBound(0.0, val, 100.0);
    }
    return 0.0;
}

QString normalizeAggregation(const QString &agg) {
    const QString upper = agg.trimmed().toUpper();
    if (upper == QLatin1String("AVG") || upper == QLatin1String("MAX") ||
        upper == QLatin1String("MIN") || upper == QLatin1String("SUM") ||
        upper == QLatin1String("COUNT")) {
        return upper;
    }
    return QStringLiteral("AVG");
}

QString normalizeTimeRange(const QString &range) {
    const QString lower = range.trimmed().toLower();
    if (lower == QLatin1String("15m") || lower == QLatin1String("1h") ||
        lower == QLatin1String("6h") || lower == QLatin1String("24h") ||
        lower == QLatin1String("7d")) {
        return lower;
    }
    return QStringLiteral("1h");
}

QString normalizeInterval(const QString &interval) {
    const QString lower = interval.trimmed().toLower();
    if (lower == QLatin1String("10s") || lower == QLatin1String("1m") ||
        lower == QLatin1String("5m") || lower == QLatin1String("1h")) {
        return lower;
    }
    return QStringLiteral("1m");
}

QString intervalToWords(const QString &token) {
    if (token == QLatin1String("10s")) return QStringLiteral("10 seconds");
    if (token == QLatin1String("1m")) return QStringLiteral("1 minute");
    if (token == QLatin1String("5m")) return QStringLiteral("5 minutes");
    if (token == QLatin1String("15m")) return QStringLiteral("15 minutes");
    if (token == QLatin1String("1h")) return QStringLiteral("1 hour");
    if (token == QLatin1String("6h")) return QStringLiteral("6 hours");
    if (token == QLatin1String("24h")) return QStringLiteral("24 hours");
    if (token == QLatin1String("7d")) return QStringLiteral("7 days");
    return token;
}

QString questDbDateAddExpr(const QString &range) {
    if (range == QLatin1String("15m")) return QStringLiteral("dateadd('m', -15, now())");
    if (range == QLatin1String("1h")) return QStringLiteral("dateadd('h', -1, now())");
    if (range == QLatin1String("6h")) return QStringLiteral("dateadd('h', -6, now())");
    if (range == QLatin1String("24h")) return QStringLiteral("dateadd('h', -24, now())");
    if (range == QLatin1String("7d")) return QStringLiteral("dateadd('d', -7, now())");
    return QStringLiteral("dateadd('h', -1, now())");
}

QString iotdbTreePath(const QString &database, const QString &device) {
    const QString dev = device.trimmed();
    const QString db = database.trimmed();
    if (dev.startsWith(QLatin1String("root."), Qt::CaseInsensitive) || dev == QLatin1String("root"))
        return dev;
    if (!db.isEmpty() && !dev.isEmpty())
        return db + QLatin1Char('.') + dev;
    if (!db.isEmpty())
        return db;
    return dev.isEmpty() ? QStringLiteral("root") : dev;
}

QString iotdbPlainColumnExpr(const QString &col) {
    const QString trimmed = col.trimmed();
    if (trimmed.isEmpty())
        return QString();
    return quoteIdentifier(trimmed, DatabaseKind::IoTDb);
}

bool tryParseNumericValue(const QVariant &v, double &outVal) {
    if (!v.isValid() || v.isNull())
        return false;
    switch (v.userType()) {
    case QMetaType::SChar:
    case QMetaType::Short:
    case QMetaType::Int:
    case QMetaType::Long:
    case QMetaType::LongLong:
    case QMetaType::UChar:
    case QMetaType::UShort:
    case QMetaType::UInt:
    case QMetaType::ULong:
    case QMetaType::ULongLong:
    case QMetaType::Float:
    case QMetaType::Double: {
        const double val = v.toDouble();
        if (std::isfinite(val)) {
            outVal = val;
            return true;
        }
        return false;
    }
    case QMetaType::QString: {
        bool ok = false;
        const double val = v.toString().trimmed().toDouble(&ok);
        if (ok && std::isfinite(val)) {
            outVal = val;
            return true;
        }
        return false;
    }
    default:
        return false;
    }
}

qint64 normalizeEpochToMs(qint64 raw) {
    const qint64 absRaw = raw < 0 ? -raw : raw;
    if (absRaw >= 1000000000000000LL) // nanoseconds (>= 1e15)
        return raw / 1000000LL;
    if (absRaw >= 1000000000000LL) // microseconds or ms? 1e12 ms is year 2001..33658; wait: 1e14 us is ~1973, 1e15 is ns
        return absRaw >= 100000000000000LL ? (raw / 1000LL) : raw;
    if (absRaw >= 1000000000LL && absRaw < 100000000000LL) // seconds (~1e9 .. 1e11)
        return raw * 1000LL;
    return raw;
}

bool tryParseTimestampMs(const QVariant &v, qint64 &outMs, QString &outLabel) {
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::QDateTime) {
        const QDateTime dt = v.toDateTime();
        if (dt.isValid()) {
            outMs = dt.toMSecsSinceEpoch();
            outLabel = dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            return true;
        }
    }
    if (v.userType() == QMetaType::QDate) {
        const QDate d = v.toDate();
        if (d.isValid()) {
            const QDateTime dt(d, QTime(0, 0));
            outMs = dt.toMSecsSinceEpoch();
            outLabel = d.toString(Qt::ISODate);
            return true;
        }
    }
    if (v.userType() == QMetaType::LongLong || v.userType() == QMetaType::ULongLong ||
        v.userType() == QMetaType::Int || v.userType() == QMetaType::UInt) {
        const qint64 raw = v.toLongLong();
        outMs = normalizeEpochToMs(raw);
        const QDateTime dt = QDateTime::fromMSecsSinceEpoch(outMs);
        outLabel = (dt.isValid() && outMs > 946684800000LL)
            ? dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
            : QString::number(raw);
        return true;
    }

    const QString text = v.toString().trimmed();
    if (text.isEmpty())
        return false;
    QDateTime dt = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!dt.isValid())
        dt = QDateTime::fromString(text, Qt::ISODate);
    if (!dt.isValid())
        dt = QDateTime::fromString(text, QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    if (!dt.isValid())
        dt = QDateTime::fromString(text, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (!dt.isValid())
        dt = QDateTime::fromString(text, QStringLiteral("yyyy/MM/dd HH:mm:ss"));
    if (dt.isValid()) {
        outMs = dt.toMSecsSinceEpoch();
        outLabel = text;
        return true;
    }
    bool ok = false;
    const qint64 num = text.toLongLong(&ok);
    if (ok) {
        outMs = normalizeEpochToMs(num);
        outLabel = text;
        return true;
    }
    return false;
}

int detectTimeColumnIndex(const QueryResult &result) {
    for (int i = 0; i < result.columns.size(); ++i) {
        const QString colLower = result.columns.at(i).trimmed().toLower();
        if (colLower == QLatin1String("ts") || colLower == QLatin1String("time") ||
            colLower == QLatin1String("_wstart") || colLower == QLatin1String("timestamp") ||
            colLower == QLatin1String("k_timestamp") || colLower == QLatin1String("date_bin") ||
            colLower == QLatin1String("time_bucket")) {
            return i;
        }
        const QString typeUpper = result.columnTypes.value(i).trimmed().toUpper();
        if (typeUpper.contains(QLatin1String("TIMESTAMP")) || typeUpper.contains(QLatin1String("DATETIME")) ||
            typeUpper == QLatin1String("DATE")) {
            return i;
        }
    }
    return 0;
}

bool isNumericTimeSeriesColumn(const QueryResult &result, int col, int timeCol) {
    if (col == timeCol || col < 0 || col >= result.columns.size())
        return false;
    const QString declared = result.columnTypes.value(col).trimmed().toUpper();
    if (declared.contains(QLatin1String("CHAR")) || declared.contains(QLatin1String("TEXT")) ||
        declared.contains(QLatin1String("STRING")) || declared.contains(QLatin1String("BOOL"))) {
        return false;
    }
    int checked = 0;
    int numericHits = 0;
    for (int r = 0; r < result.rows.size() && checked < 30; ++r) {
        const auto &row = result.rows.at(r);
        if (col >= row.size())
            continue;
        const auto &cell = row.at(col);
        if (!cell.isValid() || cell.isNull())
            continue;
        ++checked;
        double dummy = 0.0;
        if (tryParseNumericValue(cell, dummy))
            ++numericHits;
    }
    return checked > 0 && numericHits == checked;
}

struct OlapTsEngineSpec {
    DatabaseKind kind;
    OlapTsWorkbenchMode mode;
    const char *databasesSql;
};

constexpr OlapTsEngineSpec kOlapTsEngineSpecs[] = {
    {DatabaseKind::ClickHouse, OlapTsWorkbenchMode::OlapAnalytics, nullptr},
    {DatabaseKind::Doris, OlapTsWorkbenchMode::OlapAnalytics, nullptr},
    {DatabaseKind::StarRocks, OlapTsWorkbenchMode::OlapAnalytics, nullptr},
    {DatabaseKind::SelectDb, OlapTsWorkbenchMode::OlapAnalytics, nullptr},
    {DatabaseKind::Tdengine, OlapTsWorkbenchMode::TimeSeries, "SHOW DATABASES"},
    {DatabaseKind::IoTDb, OlapTsWorkbenchMode::TimeSeries, "SHOW DATABASES"},
    {DatabaseKind::QuestDb, OlapTsWorkbenchMode::TimeSeries, "SELECT DISTINCT table_name FROM tables() ORDER BY table_name"},
    {DatabaseKind::CnosDb, OlapTsWorkbenchMode::TimeSeries, "SHOW DATABASES"},
    {DatabaseKind::KwDb, OlapTsWorkbenchMode::TimeSeries, "SHOW DATABASES"},
};

const OlapTsEngineSpec *findOlapTsEngineSpec(DatabaseKind kind) {
    for (const auto &spec : kOlapTsEngineSpecs) {
        if (spec.kind == kind)
            return &spec;
    }
    return nullptr;
}

} // namespace

bool supportsOlapTsWorkbench(DatabaseKind kind) {
    return findOlapTsEngineSpec(kind) != nullptr;
}

OlapTsWorkbenchMode olapTsWorkbenchMode(DatabaseKind kind) {
    const auto *spec = findOlapTsEngineSpec(kind);
    return spec ? spec->mode : OlapTsWorkbenchMode::OlapAnalytics;
}

QString olapTsWorkbenchModeKey(OlapTsWorkbenchMode mode) {
    return mode == OlapTsWorkbenchMode::TimeSeries
        ? QStringLiteral("timeSeries")
        : QStringLiteral("olapAnalytics");
}

double computeCompressionRatio(qint64 uncompressedBytes, qint64 compressedBytes) {
    if (uncompressedBytes <= 0 || compressedBytes <= 0)
        return 0.0;
    return static_cast<double>(uncompressedBytes) / static_cast<double>(compressedBytes);
}

QString formatByteSize(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    static const char *units[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    double val = static_cast<double>(bytes);
    int unit = 0;
    while (val >= 1024.0 && unit < 5) {
        val /= 1024.0;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(QString::number(val, 'f', 2), QLatin1String(units[unit]));
}

QString formatCompressionRatio(double ratio) {
    if (!std::isfinite(ratio) || ratio <= 0.0)
        return QStringLiteral("-");
    return QStringLiteral("%1x").arg(QString::number(ratio, 'f', 2));
}

QString buildOlapDatabasesSql(DatabaseKind kind) {
    if (kind == DatabaseKind::ClickHouse)
        return applyClickHouseSafeSettings(QStringLiteral("SELECT name FROM system.databases ORDER BY name"));
    return QStringLiteral("SHOW DATABASES");
}

QString buildOlapTablesSql(DatabaseKind kind, const QString &database) {
    const QString db = database.trimmed();
    if (kind == DatabaseKind::ClickHouse) {
        QString sql = QStringLiteral("SELECT database, name, engine FROM system.tables");
        if (!db.isEmpty())
            sql += QStringLiteral(" WHERE database = %1").arg(sqlStringLiteral(db));
        sql += QStringLiteral(" ORDER BY database, name LIMIT 1000");
        return applyClickHouseSafeSettings(sql);
    }
    if (!db.isEmpty()) {
        return QStringLiteral(
                   "SELECT TABLE_SCHEMA, TABLE_NAME, ENGINE FROM information_schema.TABLES "
                   "WHERE TABLE_SCHEMA = %1 ORDER BY TABLE_NAME LIMIT 1000")
            .arg(sqlStringLiteral(db));
    }
    return QStringLiteral(
        "SELECT TABLE_SCHEMA, TABLE_NAME, ENGINE FROM information_schema.TABLES "
        "WHERE TABLE_SCHEMA NOT IN ('information_schema', '__internal_schema') "
        "ORDER BY TABLE_SCHEMA, TABLE_NAME LIMIT 1000");
}

QString buildClickHousePartitionsSql(const QString &database, const QString &table, bool activeOnly) {
    QStringList filters;
    if (activeOnly)
        filters << QStringLiteral("active = 1");
    const QString db = database.trimmed();
    if (!db.isEmpty())
        filters << QStringLiteral("database = %1").arg(sqlStringLiteral(db));
    const QString tbl = table.trimmed();
    if (!tbl.isEmpty())
        filters << QStringLiteral("table = %1").arg(sqlStringLiteral(tbl));

    QString sql = QStringLiteral(
        "SELECT database, table, partition, count() AS parts_count, "
        "sum(rows) AS total_rows, "
        "sum(data_uncompressed_bytes) AS uncompressed_bytes, "
        "sum(data_compressed_bytes) AS compressed_bytes, "
        "max(active) AS has_active, "
        "max(modification_time) AS last_modified "
        "FROM system.parts");
    if (!filters.isEmpty())
        sql += QStringLiteral(" WHERE ") + filters.join(QStringLiteral(" AND "));
    sql += QStringLiteral(" GROUP BY database, table, partition ORDER BY compressed_bytes DESC LIMIT 500");
    return applyClickHouseSafeSettings(sql);
}

QString buildClickHouseSlowQueriesSql(int timeWindowMinutes, qint64 minDurationMs, int limit) {
    const int boundedWindow = qBound(1, timeWindowMinutes, 10080);
    const qint64 boundedMinMs = qMax<qint64>(0, minDurationMs);
    const int boundedLimit = qBound(1, limit, 200);
    const QString sql = QStringLiteral(
                            "SELECT event_time, query_id, user, query_duration_ms, "
                            "memory_usage, read_rows, read_bytes, result_rows, "
                            "type, exception_code, query "
                            "FROM system.query_log "
                            "WHERE type IN ('QueryFinish', 'ExceptionWhileProcessing') "
                            "AND event_time >= now() - INTERVAL %1 MINUTE "
                            "AND query_duration_ms >= %2 "
                            "ORDER BY query_duration_ms DESC "
                            "LIMIT %3")
                            .arg(boundedWindow)
                            .arg(boundedMinMs)
                            .arg(boundedLimit);
    return applyClickHouseSafeSettings(sql);
}

QString buildClickHouseMergesSql(int limit) {
    const int boundedLimit = qBound(1, limit, 200);
    const QString sql = QStringLiteral(
                            "SELECT database, table, elapsed, progress, num_parts, "
                            "total_size_bytes_compressed, rows_read, rows_written, "
                            "result_part_name, merge_type "
                            "FROM system.merges "
                            "ORDER BY elapsed DESC "
                            "LIMIT %1")
                            .arg(boundedLimit);
    return applyClickHouseSafeSettings(sql);
}

QString buildClickHouseMutationsSql(bool onlyUnfinished, int limit) {
    const int boundedLimit = qBound(1, limit, 200);
    QString sql = QStringLiteral(
        "SELECT database, table, mutation_id, command, create_time, "
        "parts_to_do, is_done, latest_failed_part, latest_fail_reason "
        "FROM system.mutations");
    if (onlyUnfinished)
        sql += QStringLiteral(" WHERE is_done = 0");
    sql += QStringLiteral(" ORDER BY create_time DESC LIMIT %1").arg(boundedLimit);
    return applyClickHouseSafeSettings(sql);
}

QString buildClickHouseReplicasSql(const QString &database, int limit) {
    const int boundedLimit = qBound(1, limit, 500);
    QString sql = QStringLiteral(
        "SELECT database, table, is_leader, is_readonly, is_session_expired, "
        "future_parts, parts_to_check, queue_size, inserts_in_queue, "
        "merges_in_queue, absolute_delay, active_replicas, total_replicas, "
        "zookeeper_exception "
        "FROM system.replicas");
    const QString db = database.trimmed();
    if (!db.isEmpty())
        sql += QStringLiteral(" WHERE database = %1").arg(sqlStringLiteral(db));
    sql += QStringLiteral(" ORDER BY absolute_delay DESC, database, table LIMIT %1").arg(boundedLimit);
    return applyClickHouseSafeSettings(sql);
}

QString buildClickHouseTopologySql(const QString &database, int limit) {
    const int boundedLimit = qBound(1, limit, 500);
    QString sql = QStringLiteral(
        "SELECT database, name, engine, total_rows, total_bytes, "
        "create_table_query, dependencies_database, dependencies_table "
        "FROM system.tables "
        "WHERE (engine LIKE '%Distributed%' OR engine LIKE '%MaterializedView%' "
        "OR engine LIKE '%MergeTree%' OR length(dependencies_table) > 0)");
    const QString db = database.trimmed();
    if (!db.isEmpty())
        sql += QStringLiteral(" AND database = %1").arg(sqlStringLiteral(db));
    sql += QStringLiteral(" ORDER BY database, name LIMIT %1").arg(boundedLimit);
    return applyClickHouseSafeSettings(sql);
}

QString buildDorisShowDataSql(DatabaseKind kind, const QString &database) {
    const QString db = database.trimmed();
    if (db.isEmpty())
        return QStringLiteral("SHOW DATA");
    return QStringLiteral("SHOW DATA FROM ") + quoteIdentifier(db, kind);
}

QString buildDorisShowPartitionsSql(DatabaseKind kind, const QString &database, const QString &table) {
    const QString tbl = table.trimmed();
    if (tbl.isEmpty())
        return QString();
    const QString db = database.trimmed();
    const QString target = db.isEmpty()
        ? quoteIdentifier(tbl, kind)
        : (quoteIdentifier(db, kind) + QLatin1Char('.') + quoteIdentifier(tbl, kind));
    return QStringLiteral("SHOW PARTITIONS FROM ") + target;
}

QString buildDorisShowAlterColumnSql(DatabaseKind kind, const QString &database) {
    const QString db = database.trimmed();
    if (db.isEmpty())
        return QStringLiteral("SHOW ALTER TABLE COLUMN");
    return QStringLiteral("SHOW ALTER TABLE COLUMN FROM ") + quoteIdentifier(db, kind);
}

QString buildDorisShowLoadSql(DatabaseKind kind, const QString &database, int limit) {
    const int boundedLimit = qBound(1, limit, 200);
    const QString db = database.trimmed();
    QString sql = db.isEmpty()
        ? QStringLiteral("SHOW LOAD")
        : QStringLiteral("SHOW LOAD FROM ") + quoteIdentifier(db, kind);
    sql += QStringLiteral(" ORDER BY CreateTime DESC LIMIT %1").arg(boundedLimit);
    return sql;
}

QString buildDorisShowBackendsSql() {
    return QStringLiteral("SHOW BACKENDS");
}

QString buildOlapSlowQueriesSql(DatabaseKind kind, int timeWindowMinutes, qint64 minDurationMs, int limit) {
    if (kind == DatabaseKind::ClickHouse)
        return buildClickHouseSlowQueriesSql(timeWindowMinutes, minDurationMs, limit);

    const int boundedLimit = qBound(1, limit, 200);
    const qint64 minSec = qMax<qint64>(0, minDurationMs / 1000);
    QString sql = QStringLiteral(
        "SELECT ID, USER, HOST, DB, COMMAND, TIME, STATE, INFO "
        "FROM information_schema.PROCESSLIST "
        "WHERE COMMAND <> 'Sleep'");
    if (minSec > 0)
        sql += QStringLiteral(" AND TIME >= %1").arg(minSec);
    sql += QStringLiteral(" ORDER BY TIME DESC LIMIT %1").arg(boundedLimit);
    return sql;
}

QString buildOlapTopologySql(DatabaseKind kind, const QString &database) {
    if (kind == DatabaseKind::ClickHouse)
        return buildClickHouseTopologySql(database);
    const QString db = database.trimmed();
    QString sql = QStringLiteral(
        "SELECT TABLE_SCHEMA, TABLE_NAME, ENGINE, TABLE_TYPE, "
        "COALESCE(TABLE_ROWS, 0) AS row_count, COALESCE(DATA_LENGTH, 0) AS data_bytes, TABLE_COMMENT "
        "FROM information_schema.TABLES");
    if (!db.isEmpty()) {
        sql += QStringLiteral(" WHERE TABLE_SCHEMA = %1").arg(sqlStringLiteral(db));
    } else {
        sql += QStringLiteral(" WHERE TABLE_SCHEMA NOT IN ('information_schema', '__internal_schema')");
    }
    sql += QStringLiteral(" ORDER BY TABLE_SCHEMA, TABLE_NAME LIMIT 500");
    return sql;
}

QVector<OlapPartitionEntry> parseClickHousePartitions(const QueryResult &result) {
    QVector<OlapPartitionEntry> out;
    const int dbIdx = colIndex(result, QStringLiteral("database"));
    const int tblIdx = colIndex(result, QStringLiteral("table"));
    const int partIdx = colIndex(result, QStringLiteral("partition"));
    const int partsIdx = colIndexAny(result, {QStringLiteral("parts_count"), QStringLiteral("parts")});
    const int rowsIdx = colIndexAny(result, {QStringLiteral("total_rows"), QStringLiteral("rows")});
    const int uncompIdx = colIndexAny(result, {QStringLiteral("uncompressed_bytes"), QStringLiteral("data_uncompressed_bytes")});
    const int compIdx = colIndexAny(result, {QStringLiteral("compressed_bytes"), QStringLiteral("data_compressed_bytes")});
    const int activeIdx = colIndexAny(result, {QStringLiteral("has_active"), QStringLiteral("active")});
    const int modIdx = colIndexAny(result, {QStringLiteral("last_modified"), QStringLiteral("modification_time")});

    for (const auto &row : result.rows) {
        OlapPartitionEntry e;
        e.database = cellStr(row, dbIdx >= 0 ? dbIdx : 0);
        e.table = cellStr(row, tblIdx >= 0 ? tblIdx : 1);
        e.partition = cellStr(row, partIdx >= 0 ? partIdx : 2);
        e.partsCount = cellInt64(row, partsIdx >= 0 ? partsIdx : 3);
        e.rows = cellInt64(row, rowsIdx >= 0 ? rowsIdx : 4);
        e.uncompressedBytes = cellInt64(row, uncompIdx >= 0 ? uncompIdx : 5);
        e.compressedBytes = cellInt64(row, compIdx >= 0 ? compIdx : 6);
        e.compressionRatio = computeCompressionRatio(e.uncompressedBytes, e.compressedBytes);
        e.active = activeIdx >= 0 ? cellBool(row, activeIdx) : true;
        e.state = e.active ? QStringLiteral("ACTIVE") : QStringLiteral("INACTIVE");
        e.lastModified = cellStr(row, modIdx >= 0 ? modIdx : 8);
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapPartitionEntry> parseDorisPartitions(const QueryResult &result,
                                                 const QString &database,
                                                 const QString &table) {
    QVector<OlapPartitionEntry> out;
    const int nameIdx = colIndexAny(result, {QStringLiteral("PartitionName"), QStringLiteral("partition_name")});
    const int bucketsIdx = colIndex(result, QStringLiteral("Buckets"));
    const int sizeIdx = colIndexAny(result, {QStringLiteral("DataSize"), QStringLiteral("data_size")});
    const int rowsIdx = colIndexAny(result, {QStringLiteral("RowCount"), QStringLiteral("row_count")});
    const int stateIdx = colIndex(result, QStringLiteral("State"));
    const int mediumIdx = colIndex(result, QStringLiteral("StorageMedium"));
    const int modIdx = colIndexAny(result, {QStringLiteral("VisibleVersionTime"), QStringLiteral("LastConsistencyCheckTime")});

    for (const auto &row : result.rows) {
        const QString partName = cellStr(row, nameIdx >= 0 ? nameIdx : 1);
        if (partName.isEmpty())
            continue;
        OlapPartitionEntry e;
        e.database = database;
        e.table = table;
        e.partition = partName;
        e.partsCount = 1;
        e.buckets = cellStr(row, bucketsIdx);
        e.rows = cellInt64(row, rowsIdx);
        const QString sizeStr = cellStr(row, sizeIdx);
        e.compressedBytes = parseDorisTableSizeBytes(sizeStr).value_or(0);
        e.uncompressedBytes = 0;
        e.compressionRatio = 0.0;
        e.state = cellStr(row, stateIdx);
        e.active = e.state.isEmpty() || e.state.compare(QLatin1String("NORMAL"), Qt::CaseInsensitive) == 0;
        e.storageMedium = cellStr(row, mediumIdx);
        e.lastModified = cellStr(row, modIdx);
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapPartitionEntry> parseDorisShowData(const QueryResult &result, const QString &database) {
    QVector<OlapPartitionEntry> out;
    const int tblIdx = colIndexAny(result, {QStringLiteral("TableName"), QStringLiteral("table_name")});
    const int sizeIdx = colIndex(result, QStringLiteral("Size"));
    const int repIdx = colIndex(result, QStringLiteral("ReplicaCount"));
    const int rowIdx = colIndexAny(result, {QStringLiteral("RowCount"), QStringLiteral("row_count")});

    for (const auto &row : result.rows) {
        const QString tbl = cellStr(row, tblIdx >= 0 ? tblIdx : 0);
        if (tbl.isEmpty() ||
            tbl.compare(QLatin1String("Total"), Qt::CaseInsensitive) == 0 ||
            tbl.compare(QLatin1String("Quota"), Qt::CaseInsensitive) == 0 ||
            tbl.compare(QLatin1String("Left"), Qt::CaseInsensitive) == 0 ||
            tbl.compare(QLatin1String("TransactionQuota"), Qt::CaseInsensitive) == 0) {
            continue;
        }
        OlapPartitionEntry e;
        e.database = database;
        e.table = tbl;
        e.partition = QStringLiteral("*");
        e.partsCount = qMax<qint64>(1, cellInt64(row, repIdx, 1));
        e.rows = rowIdx >= 0 ? cellInt64(row, rowIdx) : 0;
        const QString sizeStr = cellStr(row, sizeIdx >= 0 ? sizeIdx : 1);
        e.compressedBytes = parseDorisTableSizeBytes(sizeStr).value_or(0);
        e.uncompressedBytes = 0;
        e.compressionRatio = 0.0;
        e.active = true;
        e.state = QStringLiteral("NORMAL");
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapSlowQueryEntry> parseOlapSlowQueries(DatabaseKind kind, const QueryResult &result) {
    QVector<OlapSlowQueryEntry> out;
    if (kind == DatabaseKind::ClickHouse) {
        const int timeIdx = colIndex(result, QStringLiteral("event_time"));
        const int idIdx = colIndex(result, QStringLiteral("query_id"));
        const int userIdx = colIndex(result, QStringLiteral("user"));
        const int durIdx = colIndex(result, QStringLiteral("query_duration_ms"));
        const int memIdx = colIndex(result, QStringLiteral("memory_usage"));
        const int readRowsIdx = colIndex(result, QStringLiteral("read_rows"));
        const int readBytesIdx = colIndex(result, QStringLiteral("read_bytes"));
        const int resRowsIdx = colIndex(result, QStringLiteral("result_rows"));
        const int typeIdx = colIndex(result, QStringLiteral("type"));
        const int excIdx = colIndex(result, QStringLiteral("exception_code"));
        const int queryIdx = colIndex(result, QStringLiteral("query"));

        for (const auto &row : result.rows) {
            OlapSlowQueryEntry e;
            e.eventTime = cellStr(row, timeIdx >= 0 ? timeIdx : 0);
            e.queryId = cellStr(row, idIdx >= 0 ? idIdx : 1);
            e.user = cellStr(row, userIdx >= 0 ? userIdx : 2);
            e.durationMs = cellInt64(row, durIdx >= 0 ? durIdx : 3);
            e.memoryBytes = cellInt64(row, memIdx >= 0 ? memIdx : 4);
            e.readRows = cellInt64(row, readRowsIdx >= 0 ? readRowsIdx : 5);
            e.readBytes = cellInt64(row, readBytesIdx >= 0 ? readBytesIdx : 6);
            e.resultRows = cellInt64(row, resRowsIdx >= 0 ? resRowsIdx : 7);
            e.type = cellStr(row, typeIdx >= 0 ? typeIdx : 8);
            e.exceptionCode = cellStr(row, excIdx >= 0 ? excIdx : 9);
            e.query = cellStr(row, queryIdx >= 0 ? queryIdx : 10);
            out.append(std::move(e));
        }
        return out;
    }

    const int idIdx = colIndex(result, QStringLiteral("ID"));
    const int userIdx = colIndex(result, QStringLiteral("USER"));
    const int dbIdx = colIndex(result, QStringLiteral("DB"));
    const int cmdIdx = colIndex(result, QStringLiteral("COMMAND"));
    const int timeIdx = colIndex(result, QStringLiteral("TIME"));
    const int stateIdx = colIndex(result, QStringLiteral("STATE"));
    const int infoIdx = colIndex(result, QStringLiteral("INFO"));
    for (const auto &row : result.rows) {
        OlapSlowQueryEntry e;
        e.queryId = cellStr(row, idIdx >= 0 ? idIdx : 0);
        e.user = cellStr(row, userIdx >= 0 ? userIdx : 1);
        e.database = cellStr(row, dbIdx >= 0 ? dbIdx : 3);
        e.type = cellStr(row, stateIdx >= 0 ? stateIdx : 6);
        if (e.type.isEmpty())
            e.type = cellStr(row, cmdIdx >= 0 ? cmdIdx : 4);
        e.durationMs = cellInt64(row, timeIdx >= 0 ? timeIdx : 5) * 1000;
        e.query = cellStr(row, infoIdx >= 0 ? infoIdx : 7);
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapBackgroundJobEntry> parseClickHouseMerges(const QueryResult &result) {
    QVector<OlapBackgroundJobEntry> out;
    const int dbIdx = colIndex(result, QStringLiteral("database"));
    const int tblIdx = colIndex(result, QStringLiteral("table"));
    const int elapsedIdx = colIndex(result, QStringLiteral("elapsed"));
    const int progIdx = colIndex(result, QStringLiteral("progress"));
    const int partsIdx = colIndex(result, QStringLiteral("num_parts"));
    const int bytesIdx = colIndex(result, QStringLiteral("total_size_bytes_compressed"));
    const int partNameIdx = colIndex(result, QStringLiteral("result_part_name"));
    const int typeIdx = colIndex(result, QStringLiteral("merge_type"));

    for (const auto &row : result.rows) {
        OlapBackgroundJobEntry e;
        e.jobKind = QStringLiteral("MERGE");
        e.database = cellStr(row, dbIdx >= 0 ? dbIdx : 0);
        e.table = cellStr(row, tblIdx >= 0 ? tblIdx : 1);
        e.elapsedSeconds = cellDouble(row, elapsedIdx >= 0 ? elapsedIdx : 2);
        e.progressPercent = qBound(0.0, cellDouble(row, progIdx >= 0 ? progIdx : 3) * 100.0, 100.0);
        e.partsRemaining = cellInt64(row, partsIdx >= 0 ? partsIdx : 4);
        e.jobId = cellStr(row, partNameIdx >= 0 ? partNameIdx : 8);
        e.state = QStringLiteral("RUNNING");
        const qint64 compBytes = cellInt64(row, bytesIdx >= 0 ? bytesIdx : 5);
        const QString mergeType = cellStr(row, typeIdx >= 0 ? typeIdx : 9);
        e.commandOrDetail = QStringLiteral("%1 (%2)").arg(
            mergeType.isEmpty() ? QStringLiteral("REGULAR") : mergeType,
            formatByteSize(compBytes));
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapBackgroundJobEntry> parseClickHouseMutations(const QueryResult &result) {
    QVector<OlapBackgroundJobEntry> out;
    const int dbIdx = colIndex(result, QStringLiteral("database"));
    const int tblIdx = colIndex(result, QStringLiteral("table"));
    const int idIdx = colIndex(result, QStringLiteral("mutation_id"));
    const int cmdIdx = colIndex(result, QStringLiteral("command"));
    const int timeIdx = colIndex(result, QStringLiteral("create_time"));
    const int partsIdx = colIndex(result, QStringLiteral("parts_to_do"));
    const int doneIdx = colIndex(result, QStringLiteral("is_done"));
    const int failIdx = colIndex(result, QStringLiteral("latest_fail_reason"));

    for (const auto &row : result.rows) {
        OlapBackgroundJobEntry e;
        e.jobKind = QStringLiteral("MUTATION");
        e.database = cellStr(row, dbIdx >= 0 ? dbIdx : 0);
        e.table = cellStr(row, tblIdx >= 0 ? tblIdx : 1);
        e.jobId = cellStr(row, idIdx >= 0 ? idIdx : 2);
        e.commandOrDetail = cellStr(row, cmdIdx >= 0 ? cmdIdx : 3);
        e.createTime = cellStr(row, timeIdx >= 0 ? timeIdx : 4);
        e.partsRemaining = cellInt64(row, partsIdx >= 0 ? partsIdx : 5);
        const bool isDone = cellBool(row, doneIdx >= 0 ? doneIdx : 6);
        e.errorMessage = cellStr(row, failIdx >= 0 ? failIdx : 8);
        e.progressPercent = isDone ? 100.0 : (e.partsRemaining == 0 ? 95.0 : 0.0);
        e.state = isDone ? QStringLiteral("FINISHED")
                         : (e.errorMessage.isEmpty() ? QStringLiteral("RUNNING") : QStringLiteral("FAILED"));
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapBackgroundJobEntry> parseDorisAlterJobs(const QueryResult &result, const QString &database) {
    QVector<OlapBackgroundJobEntry> out;
    const int idIdx = colIndex(result, QStringLiteral("JobId"));
    const int tblIdx = colIndex(result, QStringLiteral("TableName"));
    const int createIdx = colIndex(result, QStringLiteral("CreateTime"));
    const int stateIdx = colIndex(result, QStringLiteral("State"));
    const int msgIdx = colIndex(result, QStringLiteral("Msg"));
    const int progIdx = colIndex(result, QStringLiteral("Progress"));

    for (const auto &row : result.rows) {
        OlapBackgroundJobEntry e;
        e.jobKind = QStringLiteral("ALTER");
        e.database = database;
        e.jobId = cellStr(row, idIdx >= 0 ? idIdx : 0);
        e.table = cellStr(row, tblIdx >= 0 ? tblIdx : 1);
        e.createTime = cellStr(row, createIdx >= 0 ? createIdx : 2);
        e.state = cellStr(row, stateIdx).toUpper();
        e.errorMessage = cellStr(row, msgIdx);
        e.progressPercent = e.state == QLatin1String("FINISHED")
            ? 100.0
            : (progIdx >= 0 ? parsePercentNumber(cellStr(row, progIdx)) : 0.0);
        e.commandOrDetail = QStringLiteral("ALTER TABLE COLUMN");
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapBackgroundJobEntry> parseDorisLoadJobs(const QueryResult &result, const QString &database) {
    QVector<OlapBackgroundJobEntry> out;
    const int idIdx = colIndex(result, QStringLiteral("JobId"));
    const int labelIdx = colIndex(result, QStringLiteral("Label"));
    const int stateIdx = colIndex(result, QStringLiteral("State"));
    const int progIdx = colIndex(result, QStringLiteral("Progress"));
    const int typeIdx = colIndex(result, QStringLiteral("Type"));
    const int errIdx = colIndex(result, QStringLiteral("ErrorMsg"));
    const int createIdx = colIndex(result, QStringLiteral("CreateTime"));

    for (const auto &row : result.rows) {
        OlapBackgroundJobEntry e;
        e.jobKind = QStringLiteral("LOAD");
        e.database = database;
        e.jobId = cellStr(row, idIdx >= 0 ? idIdx : 0);
        e.table = cellStr(row, labelIdx >= 0 ? labelIdx : 1);
        e.state = cellStr(row, stateIdx).toUpper();
        e.progressPercent = e.state == QLatin1String("FINISHED")
            ? 100.0
            : parsePercentNumber(cellStr(row, progIdx));
        e.commandOrDetail = cellStr(row, typeIdx);
        e.errorMessage = cellStr(row, errIdx);
        e.createTime = cellStr(row, createIdx);
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapReplicaOrBackendEntry> parseClickHouseReplicas(const QueryResult &result) {
    QVector<OlapReplicaOrBackendEntry> out;
    const int dbIdx = colIndex(result, QStringLiteral("database"));
    const int tblIdx = colIndex(result, QStringLiteral("table"));
    const int leaderIdx = colIndex(result, QStringLiteral("is_leader"));
    const int roIdx = colIndex(result, QStringLiteral("is_readonly"));
    const int expIdx = colIndex(result, QStringLiteral("is_session_expired"));
    const int queueIdx = colIndex(result, QStringLiteral("queue_size"));
    const int delayIdx = colIndex(result, QStringLiteral("absolute_delay"));
    const int activeIdx = colIndex(result, QStringLiteral("active_replicas"));
    const int totalIdx = colIndex(result, QStringLiteral("total_replicas"));
    const int zkIdx = colIndex(result, QStringLiteral("zookeeper_exception"));

    for (const auto &row : result.rows) {
        OlapReplicaOrBackendEntry e;
        e.kind = QStringLiteral("REPLICA");
        e.database = cellStr(row, dbIdx >= 0 ? dbIdx : 0);
        e.table = cellStr(row, tblIdx >= 0 ? tblIdx : 1);
        const bool isLeader = cellBool(row, leaderIdx);
        const bool isRo = cellBool(row, roIdx);
        const bool isExp = cellBool(row, expIdx);
        e.queueSize = cellInt64(row, queueIdx);
        e.delaySeconds = cellInt64(row, delayIdx);
        e.activeReplicas = cellInt64(row, activeIdx);
        e.totalReplicas = cellInt64(row, totalIdx);
        e.errorMessage = cellStr(row, zkIdx);
        e.nodeNameOrHost = isLeader ? QStringLiteral("Leader") : QStringLiteral("Follower");
        e.healthy = !isRo && !isExp && e.errorMessage.isEmpty() &&
                    (e.totalReplicas <= 0 || e.activeReplicas >= e.totalReplicas);
        if (isRo) e.status = QStringLiteral("READONLY");
        else if (isExp) e.status = QStringLiteral("SESSION_EXPIRED");
        else if (!e.healthy) e.status = QStringLiteral("DEGRADED");
        else e.status = QStringLiteral("HEALTHY");
        e.capacityInfo = QStringLiteral("%1/%2").arg(e.activeReplicas).arg(e.totalReplicas);
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapReplicaOrBackendEntry> parseDorisBackends(const QueryResult &result) {
    QVector<OlapReplicaOrBackendEntry> out;
    const int idIdx = colIndex(result, QStringLiteral("BackendId"));
    const int hostIdx = colIndexAny(result, {QStringLiteral("Host"), QStringLiteral("IP")});
    const int portIdx = colIndex(result, QStringLiteral("HeartbeatPort"));
    const int aliveIdx = colIndex(result, QStringLiteral("Alive"));
    const int tabletIdx = colIndex(result, QStringLiteral("TabletNum"));
    const int usedIdx = colIndex(result, QStringLiteral("DataUsedCapacity"));
    const int totalIdx = colIndex(result, QStringLiteral("TotalCapacity"));
    const int pctIdx = colIndex(result, QStringLiteral("UsedPct"));
    const int errIdx = colIndex(result, QStringLiteral("ErrMsg"));

    for (const auto &row : result.rows) {
        OlapReplicaOrBackendEntry e;
        e.kind = QStringLiteral("BACKEND");
        e.database = cellStr(row, idIdx >= 0 ? idIdx : 0);
        const QString host = cellStr(row, hostIdx >= 0 ? hostIdx : 1);
        const QString port = cellStr(row, portIdx);
        e.nodeNameOrHost = port.isEmpty() ? host : QStringLiteral("%1:%2").arg(host, port);
        e.table = e.nodeNameOrHost;
        e.healthy = cellBool(row, aliveIdx);
        e.status = e.healthy ? QStringLiteral("ALIVE") : QStringLiteral("DEAD");
        e.activeReplicas = cellInt64(row, tabletIdx);
        e.totalReplicas = e.activeReplicas;
        const QString used = cellStr(row, usedIdx);
        const QString total = cellStr(row, totalIdx);
        const QString pct = cellStr(row, pctIdx);
        e.capacityInfo = QStringLiteral("%1 / %2 (%3)").arg(
            used.isEmpty() ? QStringLiteral("-") : used,
            total.isEmpty() ? QStringLiteral("-") : total,
            pct.isEmpty() ? QStringLiteral("-") : pct);
        e.errorMessage = cellStr(row, errIdx);
        out.append(std::move(e));
    }
    return out;
}

QVector<OlapTopologyEntry> parseOlapTopology(DatabaseKind kind, const QueryResult &result) {
    QVector<OlapTopologyEntry> out;
    if (kind == DatabaseKind::ClickHouse) {
        const int dbIdx = colIndex(result, QStringLiteral("database"));
        const int nameIdx = colIndex(result, QStringLiteral("name"));
        const int engIdx = colIndex(result, QStringLiteral("engine"));
        const int rowsIdx = colIndex(result, QStringLiteral("total_rows"));
        const int bytesIdx = colIndex(result, QStringLiteral("total_bytes"));
        const int ddlIdx = colIndex(result, QStringLiteral("create_table_query"));
        const int depDbIdx = colIndex(result, QStringLiteral("dependencies_database"));
        const int depTblIdx = colIndex(result, QStringLiteral("dependencies_table"));

        for (const auto &row : result.rows) {
            OlapTopologyEntry e;
            e.database = cellStr(row, dbIdx >= 0 ? dbIdx : 0);
            e.name = cellStr(row, nameIdx >= 0 ? nameIdx : 1);
            e.engine = cellStr(row, engIdx >= 0 ? engIdx : 2);
            e.rows = cellInt64(row, rowsIdx >= 0 ? rowsIdx : 3);
            e.bytes = cellInt64(row, bytesIdx >= 0 ? bytesIdx : 4);
            e.definition = cellStr(row, ddlIdx >= 0 ? ddlIdx : 5);
            const QString depDb = cellStr(row, depDbIdx);
            const QString depTbl = cellStr(row, depTblIdx);
            e.dependencies = depDb.isEmpty() ? depTbl : QStringLiteral("%1 -> %2").arg(depDb, depTbl);
            if (e.engine.contains(QLatin1String("MaterializedView"), Qt::CaseInsensitive))
                e.kind = QStringLiteral("MaterializedView");
            else if (e.engine.contains(QLatin1String("Distributed"), Qt::CaseInsensitive))
                e.kind = QStringLiteral("Distributed");
            else
                e.kind = QStringLiteral("Table");
            out.append(std::move(e));
        }
        return out;
    }

    const int dbIdx = colIndex(result, QStringLiteral("TABLE_SCHEMA"));
    const int nameIdx = colIndex(result, QStringLiteral("TABLE_NAME"));
    const int engIdx = colIndex(result, QStringLiteral("ENGINE"));
    const int typeIdx = colIndex(result, QStringLiteral("TABLE_TYPE"));
    const int rowsIdx = colIndexAny(result, {QStringLiteral("row_count"), QStringLiteral("TABLE_ROWS")});
    const int bytesIdx = colIndexAny(result, {QStringLiteral("data_bytes"), QStringLiteral("DATA_LENGTH")});
    const int cmtIdx = colIndex(result, QStringLiteral("TABLE_COMMENT"));

    for (const auto &row : result.rows) {
        OlapTopologyEntry e;
        e.database = cellStr(row, dbIdx >= 0 ? dbIdx : 0);
        e.name = cellStr(row, nameIdx >= 0 ? nameIdx : 1);
        e.engine = cellStr(row, engIdx >= 0 ? engIdx : 2);
        e.kind = cellStr(row, typeIdx >= 0 ? typeIdx : 3);
        e.rows = cellInt64(row, rowsIdx);
        e.bytes = cellInt64(row, bytesIdx);
        e.definition = cellStr(row, cmtIdx);
        out.append(std::move(e));
    }
    return out;
}

QString buildTimeSeriesDatabasesSql(DatabaseKind kind, bool iotdbTable) {
    Q_UNUSED(iotdbTable);
    const auto *spec = findOlapTsEngineSpec(kind);
    if (spec && spec->databasesSql)
        return QString::fromLatin1(spec->databasesSql);
    return QStringLiteral("SHOW DATABASES");
}

namespace {

using TsCatalogBuilder = QString (*)(const QString &db, bool supertables, bool iotdbTable);
using TsDescribeBuilder = QString (*)(DatabaseKind kind, const QString &db, const QString &target, bool iotdbTable);
using TsQueryBuilder = QString (*)(const TimeSeriesQueryOptions &options,
                                   const QString &db,
                                   const QString &targetRaw,
                                   const QString &agg,
                                   const QString &range,
                                   const QString &interval,
                                   int limit,
                                   const QStringList &cleanCols);
using TsStorageBuilder = QString (*)(const QString &db);

QStringList buildTsAggProjections(DatabaseKind kind, const QStringList &cleanCols, const QString &agg, bool aliasSameName) {
    if (cleanCols.isEmpty())
        return QStringList{QStringLiteral("COUNT(*) AS total_count")};
    QStringList exprs;
    for (const QString &col : cleanCols) {
        const QString qCol = quoteIdentifier(col, kind);
        if (aliasSameName)
            exprs << QStringLiteral("%1(%2) AS %2").arg(agg, qCol);
        else
            exprs << QStringLiteral("%1(%2)").arg(agg, qCol);
    }
    return exprs;
}

QString tsCatalogTdengine(const QString &db, bool supertables, bool) {
    if (supertables) {
        return db.isEmpty()
            ? QStringLiteral("SELECT db_name, stable_name, columns, tags, tables FROM information_schema.ins_stables ORDER BY db_name, stable_name LIMIT 1000")
            : QStringLiteral("SELECT stable_name, created_time, columns, tags, tables FROM information_schema.ins_stables WHERE db_name = %1 ORDER BY stable_name LIMIT 1000")
                  .arg(sqlStringLiteral(db));
    }
    if (db.isEmpty()) {
        return QStringLiteral(
            "SELECT db_name, table_name, stable_name, type, table_comment "
            "FROM information_schema.ins_tables ORDER BY db_name, table_name LIMIT 1000");
    }
    return QStringLiteral(
               "SELECT table_name, stable_name, type, table_comment "
               "FROM information_schema.ins_tables WHERE db_name = %1 ORDER BY table_name LIMIT 1000")
        .arg(sqlStringLiteral(db));
}

QString tsCatalogIoTDb(const QString &db, bool, bool iotdbTable) {
    if (iotdbTable) {
        if (db.isEmpty())
            return QStringLiteral("SHOW DATABASES");
        return QStringLiteral("SHOW TABLES FROM ") + quoteIdentifier(db, DatabaseKind::IoTDb);
    }
    const QString prefix = db.isEmpty() ? QStringLiteral("root") : db;
    return QStringLiteral("SHOW DEVICES %1.** LIMIT 500").arg(prefix);
}

QString tsCatalogQuestDb(const QString &, bool, bool) {
    return QStringLiteral(
        "SELECT table_name, designatedTimestamp, partitionBy, walEnabled "
        "FROM tables() ORDER BY table_name");
}

QString tsCatalogCnosDb(const QString &db, bool, bool) {
    QString sql = QStringLiteral("SELECT table_name, table_engine FROM information_schema.tables");
    if (!db.isEmpty())
        sql += QStringLiteral(" WHERE table_database = %1").arg(sqlStringLiteral(db));
    sql += QStringLiteral(" ORDER BY table_name LIMIT 1000");
    return sql;
}

QString tsCatalogKwDb(const QString &db, bool, bool) {
    const QString prefix = db.isEmpty()
        ? QStringLiteral("information_schema.tables")
        : (quoteIdentifier(db, DatabaseKind::KwDb) + QStringLiteral(".information_schema.tables"));
    return QStringLiteral(
               "SELECT table_name, table_type FROM %1 "
               "WHERE table_schema = 'public' ORDER BY table_name LIMIT 1000")
        .arg(prefix);
}

QString tsDescribeQualified(DatabaseKind kind, const QString &db, const QString &target, bool) {
    const QString qTarget = db.isEmpty()
        ? quoteIdentifier(target, kind)
        : (quoteIdentifier(db, kind) + QLatin1Char('.') + quoteIdentifier(target, kind));
    return QStringLiteral("DESCRIBE ") + qTarget;
}

QString tsDescribeIoTDb(DatabaseKind kind, const QString &db, const QString &target, bool iotdbTable) {
    if (iotdbTable) {
        const QString qTarget = db.isEmpty()
            ? quoteIdentifier(target, kind)
            : (quoteIdentifier(db, kind) + QLatin1Char('.') + quoteIdentifier(target, kind));
        return QStringLiteral("DESCRIBE %1 DETAILS").arg(qTarget);
    }
    return QStringLiteral("SHOW TIMESERIES %1.* LIMIT 500").arg(iotdbTreePath(db, target));
}

QString tsDescribeQuestDb(DatabaseKind kind, const QString &, const QString &target, bool) {
    return QStringLiteral("SHOW COLUMNS FROM ") + quoteIdentifier(target, kind);
}

QString tsDescribeKwDb(DatabaseKind kind, const QString &db, const QString &target, bool) {
    const QString qTarget = db.isEmpty()
        ? (QStringLiteral("public.") + quoteIdentifier(target, kind))
        : (quoteIdentifier(db, kind) + QStringLiteral(".public.") + quoteIdentifier(target, kind));
    return QStringLiteral("SHOW COLUMNS FROM ") + qTarget;
}

QString tsQueryTdengine(const TimeSeriesQueryOptions &options, const QString &db, const QString &targetRaw,
                        const QString &agg, const QString &range, const QString &interval, int limit, const QStringList &cleanCols) {
    const QString timeCol = quoteIdentifier(
        options.timestampColumn.trimmed().isEmpty() ? QStringLiteral("ts") : options.timestampColumn.trimmed(),
        DatabaseKind::Tdengine);
    const QString target = db.isEmpty()
        ? quoteIdentifier(targetRaw, DatabaseKind::Tdengine)
        : (quoteIdentifier(db, DatabaseKind::Tdengine) + QLatin1Char('.') + quoteIdentifier(targetRaw, DatabaseKind::Tdengine));
    const QStringList proj = buildTsAggProjections(DatabaseKind::Tdengine, cleanCols, agg, true);
    return QStringLiteral(
               "SELECT _wstart AS ts, %1 FROM %2 "
               "WHERE %3 >= NOW - %4 INTERVAL(%5) LIMIT %6")
        .arg(proj.join(QStringLiteral(", ")), target, timeCol, range, interval)
        .arg(limit);
}

QString tsQueryIoTDb(const TimeSeriesQueryOptions &options, const QString &db, const QString &targetRaw,
                     const QString &agg, const QString &range, const QString &interval, int limit, const QStringList &cleanCols) {
    if (options.iotdbTable) {
        const QString timeCol = quoteIdentifier(
            options.timestampColumn.trimmed().isEmpty() ? QStringLiteral("time") : options.timestampColumn.trimmed(),
            DatabaseKind::IoTDb);
        const QString target = db.isEmpty()
            ? quoteIdentifier(targetRaw, DatabaseKind::IoTDb)
            : (quoteIdentifier(db, DatabaseKind::IoTDb) + QLatin1Char('.') + quoteIdentifier(targetRaw, DatabaseKind::IoTDb));
        const QStringList proj = buildTsAggProjections(DatabaseKind::IoTDb, cleanCols, agg, true);
        return QStringLiteral(
                   "SELECT DATE_BIN(%1, %2) AS ts, %3 FROM %4 "
                   "WHERE %2 >= NOW() - %5 GROUP BY 1 ORDER BY 1 LIMIT %6")
            .arg(interval, timeCol, proj.join(QStringLiteral(", ")), target, range)
            .arg(limit);
    }
    const QString path = iotdbTreePath(db, targetRaw);
    QStringList proj;
    if (cleanCols.isEmpty()) {
        proj << QStringLiteral("COUNT(*)");
    } else {
        for (const QString &col : cleanCols)
            proj << QStringLiteral("%1(%2)").arg(agg, iotdbPlainColumnExpr(col));
    }
    return QStringLiteral(
               "SELECT %1 FROM %2 GROUP BY ([now() - %3, now()), %4) LIMIT %5")
        .arg(proj.join(QStringLiteral(", ")), path, range, interval)
        .arg(limit);
}

QString tsQueryQuestDb(const TimeSeriesQueryOptions &options, const QString &, const QString &targetRaw,
                       const QString &agg, const QString &range, const QString &interval, int limit, const QStringList &cleanCols) {
    const QString timeCol = quoteIdentifier(
        options.timestampColumn.trimmed().isEmpty() ? QStringLiteral("timestamp") : options.timestampColumn.trimmed(),
        DatabaseKind::QuestDb);
    const QString target = quoteIdentifier(targetRaw, DatabaseKind::QuestDb);
    const QStringList proj = buildTsAggProjections(DatabaseKind::QuestDb, cleanCols, agg, true);
    return QStringLiteral(
               "SELECT %1 AS ts, %2 FROM %3 "
               "WHERE %1 >= %4 SAMPLE BY %5 ALIGN TO CALENDAR LIMIT %6")
        .arg(timeCol, proj.join(QStringLiteral(", ")), target, questDbDateAddExpr(range), interval)
        .arg(limit);
}

QString tsQueryCnosDb(const TimeSeriesQueryOptions &options, const QString &db, const QString &targetRaw,
                      const QString &agg, const QString &range, const QString &interval, int limit, const QStringList &cleanCols) {
    const QString timeCol = quoteIdentifier(
        options.timestampColumn.trimmed().isEmpty() ? QStringLiteral("time") : options.timestampColumn.trimmed(),
        DatabaseKind::CnosDb);
    const QString target = db.isEmpty()
        ? quoteIdentifier(targetRaw, DatabaseKind::CnosDb)
        : (quoteIdentifier(db, DatabaseKind::CnosDb) + QLatin1Char('.') + quoteIdentifier(targetRaw, DatabaseKind::CnosDb));
    const QStringList proj = buildTsAggProjections(DatabaseKind::CnosDb, cleanCols, agg, true);
    return QStringLiteral(
               "SELECT DATE_BIN(INTERVAL '%1', %2) AS ts, %3 FROM %4 "
               "WHERE %2 >= NOW() - INTERVAL '%5' GROUP BY ts ORDER BY ts ASC LIMIT %6")
        .arg(intervalToWords(interval), timeCol, proj.join(QStringLiteral(", ")), target, intervalToWords(range))
        .arg(limit);
}

QString tsQueryKwDb(const TimeSeriesQueryOptions &options, const QString &db, const QString &targetRaw,
                    const QString &agg, const QString &range, const QString &interval, int limit, const QStringList &cleanCols) {
    const QString timeCol = quoteIdentifier(
        options.timestampColumn.trimmed().isEmpty() ? QStringLiteral("k_timestamp") : options.timestampColumn.trimmed(),
        DatabaseKind::KwDb);
    const QString target = db.isEmpty()
        ? (QStringLiteral("public.") + quoteIdentifier(targetRaw, DatabaseKind::KwDb))
        : (quoteIdentifier(db, DatabaseKind::KwDb) + QStringLiteral(".public.") + quoteIdentifier(targetRaw, DatabaseKind::KwDb));
    const QStringList proj = buildTsAggProjections(DatabaseKind::KwDb, cleanCols, agg, true);
    return QStringLiteral(
               "SELECT time_bucket(%1, '%2') AS ts, %3 FROM %4 "
               "WHERE %1 >= now() - INTERVAL '%5' GROUP BY ts ORDER BY ts ASC LIMIT %6")
        .arg(timeCol, interval, proj.join(QStringLiteral(", ")), target, intervalToWords(range))
        .arg(limit);
}

QString tsStorageTdengine(const QString &db) {
    QString sql = QStringLiteral(
        "SELECT name, ntables, vgroups, replica, strict, duration, keep, blocks, comp, status "
        "FROM information_schema.ins_databases");
    if (!db.isEmpty())
        sql += QStringLiteral(" WHERE name = %1").arg(sqlStringLiteral(db));
    sql += QStringLiteral(" ORDER BY name");
    return sql;
}

QString tsStorageIoTDb(const QString &) { return QStringLiteral("SHOW DATABASES DETAILS"); }
QString tsStorageQuestDb(const QString &) {
    return QStringLiteral(
        "SELECT table_name, designatedTimestamp, partitionBy, walEnabled, maxUncommittedRows, o3MaxLag "
        "FROM tables() ORDER BY table_name");
}
QString tsStorageShowDatabases(const QString &) { return QStringLiteral("SHOW DATABASES"); }

struct TsSqlDispatchSpec {
    DatabaseKind kind;
    TsCatalogBuilder catalog;
    TsDescribeBuilder describe;
    TsQueryBuilder query;
    TsStorageBuilder storage;
};

constexpr TsSqlDispatchSpec kTsSqlDispatchSpecs[] = {
    {DatabaseKind::Tdengine, &tsCatalogTdengine, &tsDescribeQualified, &tsQueryTdengine, &tsStorageTdengine},
    {DatabaseKind::IoTDb, &tsCatalogIoTDb, &tsDescribeIoTDb, &tsQueryIoTDb, &tsStorageIoTDb},
    {DatabaseKind::QuestDb, &tsCatalogQuestDb, &tsDescribeQuestDb, &tsQueryQuestDb, &tsStorageQuestDb},
    {DatabaseKind::CnosDb, &tsCatalogCnosDb, &tsDescribeQualified, &tsQueryCnosDb, &tsStorageShowDatabases},
    {DatabaseKind::KwDb, &tsCatalogKwDb, &tsDescribeKwDb, &tsQueryKwDb, &tsStorageShowDatabases},
};

const TsSqlDispatchSpec *findTsSqlDispatchSpec(DatabaseKind kind) {
    for (const auto &spec : kTsSqlDispatchSpecs) {
        if (spec.kind == kind)
            return &spec;
    }
    return nullptr;
}

} // namespace

QString buildTimeSeriesCatalogSql(DatabaseKind kind,
                                  const QString &database,
                                  bool supertables,
                                  bool iotdbTable) {
    const auto *spec = findTsSqlDispatchSpec(kind);
    return spec ? spec->catalog(database.trimmed(), supertables, iotdbTable) : QString();
}

QString buildTimeSeriesDescribeSql(DatabaseKind kind,
                                   const QString &database,
                                   const QString &tableOrDevice,
                                   bool iotdbTable) {
    const QString target = tableOrDevice.trimmed();
    if (target.isEmpty())
        return QString();
    const auto *spec = findTsSqlDispatchSpec(kind);
    return spec ? spec->describe(kind, database.trimmed(), target, iotdbTable) : QString();
}

QString buildTimeSeriesQuerySql(const TimeSeriesQueryOptions &options) {
    const QString targetRaw = options.tableOrDevice.trimmed();
    if (targetRaw.isEmpty())
        return QString();
    const auto *spec = findTsSqlDispatchSpec(options.kind);
    if (!spec)
        return QString();

    QStringList cleanCols;
    for (const QString &c : options.valueColumns) {
        const QString trimmed = c.trimmed();
        if (!trimmed.isEmpty())
            cleanCols << trimmed;
    }
    return spec->query(options,
                       options.database.trimmed(),
                       targetRaw,
                       normalizeAggregation(options.aggregation),
                       normalizeTimeRange(options.timeRange),
                       normalizeInterval(options.interval),
                       qBound(1, options.limit, 2000),
                       cleanCols);
}

QString buildTimeSeriesStorageSql(DatabaseKind kind, const QString &database, bool iotdbTable) {
    Q_UNUSED(iotdbTable);
    const auto *spec = findTsSqlDispatchSpec(kind);
    return spec ? spec->storage(database.trimmed()) : QString();
}

TimeSeriesPlotData extractTimeSeriesPlot(const QueryResult &result, int maxPoints) {
    TimeSeriesPlotData plot;
    plot.totalRows = result.rows.size();
    if (result.columns.isEmpty() || result.rows.isEmpty())
        return plot;

    const int cap = qBound(1, maxPoints, 10000);
    const int timeCol = detectTimeColumnIndex(result);
    plot.timeColumnName = result.columns.value(timeCol);

    QVector<int> valueCols;
    for (int c = 0; c < result.columns.size(); ++c) {
        if (isNumericTimeSeriesColumn(result, c, timeCol))
            valueCols.append(c);
    }
    if (valueCols.isEmpty()) {
        plot.note = quesail::trText(QStringLiteral("未检测到数值序列列"));
        return plot;
    }

    QVector<int> sampledIndices;
    if (result.rows.size() <= cap) {
        sampledIndices.reserve(result.rows.size());
        for (int i = 0; i < result.rows.size(); ++i)
            sampledIndices.append(i);
    } else {
        plot.truncated = true;
        sampledIndices.reserve(cap);
        if (cap == 1) {
            sampledIndices.append(0);
        } else {
            for (int i = 0; i < cap; ++i) {
                const int idx = static_cast<int>(
                    std::llround((static_cast<double>(i) * static_cast<double>(result.rows.size() - 1)) /
                                 static_cast<double>(cap - 1)));
                if (sampledIndices.isEmpty() || sampledIndices.last() != idx)
                    sampledIndices.append(idx);
            }
        }
        plot.note = quesail::trText(QStringLiteral("原始结果共 %1 行，已按 %2 点均匀抽样"))
                        .arg(result.rows.size())
                        .arg(sampledIndices.size());
    }
    plot.sampledRows = sampledIndices.size();

    QVector<TimeSeriesSeries> seriesList;
    seriesList.resize(valueCols.size());
    for (int s = 0; s < valueCols.size(); ++s) {
        seriesList[s].name = result.columns.at(valueCols.at(s));
    }

    bool anyParsedTs = false;
    bool hasAnyPoint = false;

    for (int idxPos = 0; idxPos < sampledIndices.size(); ++idxPos) {
        const int r = sampledIndices.at(idxPos);
        const auto &row = result.rows.at(r);
        qint64 tsMs = idxPos;
        QString label;
        if (timeCol < row.size() && tryParseTimestampMs(row.at(timeCol), tsMs, label)) {
            anyParsedTs = true;
        } else {
            label = cellStr(row, timeCol);
            if (label.isEmpty())
                label = QString::number(r);
            tsMs = r;
        }

        for (int s = 0; s < valueCols.size(); ++s) {
            const int c = valueCols.at(s);
            if (c >= row.size())
                continue;
            double val = 0.0;
            if (!tryParseNumericValue(row.at(c), val))
                continue;
            seriesList[s].points.append({tsMs, label, val});
            hasAnyPoint = true;
        }
    }

    if (!hasAnyPoint)
        return plot;

    bool firstGlobal = true;
    for (auto &s : seriesList) {
        if (s.points.isEmpty())
            continue;
        if (anyParsedTs) {
            std::stable_sort(s.points.begin(), s.points.end(), [](const TimeSeriesPoint &a, const TimeSeriesPoint &b) {
                return a.timestampMs < b.timestampMs;
            });
        }
        double sum = 0.0;
        s.minValue = s.points.first().value;
        s.maxValue = s.points.first().value;
        for (const auto &pt : s.points) {
            s.minValue = qMin(s.minValue, pt.value);
            s.maxValue = qMax(s.maxValue, pt.value);
            sum += pt.value;
            if (firstGlobal) {
                plot.globalMinValue = pt.value;
                plot.globalMaxValue = pt.value;
                plot.minTimestampMs = pt.timestampMs;
                plot.maxTimestampMs = pt.timestampMs;
                firstGlobal = false;
            } else {
                plot.globalMinValue = qMin(plot.globalMinValue, pt.value);
                plot.globalMaxValue = qMax(plot.globalMaxValue, pt.value);
                plot.minTimestampMs = qMin(plot.minTimestampMs, pt.timestampMs);
                plot.maxTimestampMs = qMax(plot.maxTimestampMs, pt.timestampMs);
            }
        }
        s.avgValue = sum / static_cast<double>(s.points.size());
        s.lastValue = s.points.last().value;
        plot.series.append(std::move(s));
    }

    return plot;
}

} // namespace quesail
