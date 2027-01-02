// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database_storage_usage.hpp"
#include "quesail/engine_registry.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/types.hpp"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {

namespace detail {
void collectMySqlMemory(Database &db, bool summaryOnly, const Cancellation &cancel, DatabaseStorageSnapshot &snap);
void collectPostgresMemory(Database &db, bool summaryOnly, const Cancellation &cancel, DatabaseStorageSnapshot &snap);
void collectOracleFamilyMemory(Database &db, DatabaseKind driver, const Cancellation &cancel, DatabaseStorageSnapshot &snap);
void collectSqlServerMemory(Database &db, const Cancellation &cancel, DatabaseStorageSnapshot &snap);
void collectClickHouseMemory(Database &db, const Cancellation &cancel, DatabaseStorageSnapshot &snap);
void collectFileDbMemory(Database &db, const ConnectionProfile &profile, qint64 sqlitePageSize, const Cancellation &cancel, DatabaseStorageSnapshot &snap);
} // namespace detail

namespace {

constexpr auto kHistoryDocKey = "storage-usage-history-v1";
constexpr auto kLatestSnapshotsDocKey = "storage-usage-latest-snapshots";
constexpr int kMaxLatestSnapshots = 32;
constexpr int kMaxPersistedTables = 128;
constexpr int kMaxPersistedDatabases = 32;
constexpr qint64 kGiB = 1024LL * 1024LL * 1024LL;
constexpr int kMaxTopItems = 200;

QJsonObject storageItemToJson(const StorageUsageItem &item) {
    return QJsonObject{
        {QStringLiteral("kind"), int(item.kind)},
        {QStringLiteral("database"), item.database},
        {QStringLiteral("schema"), item.schema},
        {QStringLiteral("name"), item.name},
        {QStringLiteral("dataBytes"), double(item.dataBytes)},
        {QStringLiteral("indexBytes"), double(item.indexBytes)},
        {QStringLiteral("totalBytes"), double(item.totalBytes)},
        {QStringLiteral("freeBytes"), double(item.freeBytes)},
        {QStringLiteral("estimatedRows"), double(item.estimatedRows)},
    };
}

StorageUsageItem storageItemFromJson(const QJsonObject &obj) {
    StorageUsageItem item;
    item.kind = static_cast<StorageBreakdownKind>(obj.value(QStringLiteral("kind")).toInt(int(StorageBreakdownKind::Table)));
    item.database = obj.value(QStringLiteral("database")).toString();
    item.schema = obj.value(QStringLiteral("schema")).toString();
    item.name = obj.value(QStringLiteral("name")).toString();
    item.dataBytes = static_cast<qint64>(obj.value(QStringLiteral("dataBytes")).toDouble(0.0));
    item.indexBytes = static_cast<qint64>(obj.value(QStringLiteral("indexBytes")).toDouble(0.0));
    item.totalBytes = static_cast<qint64>(obj.value(QStringLiteral("totalBytes")).toDouble(0.0));
    item.freeBytes = static_cast<qint64>(obj.value(QStringLiteral("freeBytes")).toDouble(0.0));
    item.estimatedRows = static_cast<qint64>(obj.value(QStringLiteral("estimatedRows")).toDouble(-1.0));
    return item;
}

QJsonObject snapshotToCacheJson(const DatabaseStorageSnapshot &snap) {
    QJsonArray dbs;
    const int dbCap = std::min(int(snap.databases.size()), kMaxPersistedDatabases);
    for (int i = 0; i < dbCap; ++i)
        dbs.append(storageItemToJson(snap.databases.at(i)));
    QJsonArray tbls;
    const int tblCap = std::min(int(snap.tables.size()), kMaxPersistedTables);
    for (int i = 0; i < tblCap; ++i)
        tbls.append(storageItemToJson(snap.tables.at(i)));
    return QJsonObject{
        {QStringLiteral("profileId"), snap.profileId},
        {QStringLiteral("profileName"), snap.profileName},
        {QStringLiteral("driver"), databaseKindKey(snap.driver)},
        {QStringLiteral("databaseScope"), snap.databaseScope},
        {QStringLiteral("schemaScope"), snap.schemaScope},
        {QStringLiteral("summaryOnly"), snap.summaryOnly},
        {QStringLiteral("capturedAtMs"), double(snap.capturedAtMs)},
        {QStringLiteral("totalBytes"), double(snap.totalBytes)},
        {QStringLiteral("dataBytes"), double(snap.dataBytes)},
        {QStringLiteral("indexBytes"), double(snap.indexBytes)},
        {QStringLiteral("freeBytes"), double(snap.freeBytes)},
        {QStringLiteral("databases"), dbs},
        {QStringLiteral("tables"), tbls},
    };
}

DatabaseStorageSnapshot snapshotFromCacheJson(const QJsonObject &obj) {
    DatabaseStorageSnapshot snap;
    snap.profileId = obj.value(QStringLiteral("profileId")).toString();
    snap.profileName = obj.value(QStringLiteral("profileName")).toString();
    snap.driver = databaseKindFromKey(obj.value(QStringLiteral("driver")).toString());
    snap.databaseScope = obj.value(QStringLiteral("databaseScope")).toString();
    snap.schemaScope = obj.value(QStringLiteral("schemaScope")).toString();
    snap.summaryOnly = obj.value(QStringLiteral("summaryOnly")).toBool(false);
    snap.capturedAtMs = static_cast<qint64>(obj.value(QStringLiteral("capturedAtMs")).toDouble(0.0));
    snap.totalBytes = static_cast<qint64>(obj.value(QStringLiteral("totalBytes")).toDouble(0.0));
    snap.dataBytes = static_cast<qint64>(obj.value(QStringLiteral("dataBytes")).toDouble(0.0));
    snap.indexBytes = static_cast<qint64>(obj.value(QStringLiteral("indexBytes")).toDouble(0.0));
    snap.freeBytes = static_cast<qint64>(obj.value(QStringLiteral("freeBytes")).toDouble(0.0));
    const QJsonArray dbs = obj.value(QStringLiteral("databases")).toArray();
    for (int i = 0; i < int(dbs.size()) && i < kMaxPersistedDatabases; ++i)
        snap.databases.append(storageItemFromJson(dbs.at(i).toObject()));
    const QJsonArray tbls = obj.value(QStringLiteral("tables")).toArray();
    for (int i = 0; i < int(tbls.size()) && i < kMaxPersistedTables; ++i)
        snap.tables.append(storageItemFromJson(tbls.at(i).toObject()));
    return snap;
}

void saveLatestSnapshotCache(const QString &storePath, const DatabaseStorageSnapshot &incoming) {
    auto cacheKey = [](const QString &pid, const QString &db) {
        return pid.trimmed() + QLatin1Char('\n') + db.trimmed();
    };
    QVector<DatabaseStorageSnapshot> list = loadLatestStorageSnapshots(storePath);
    const QString key = cacheKey(incoming.profileId, incoming.databaseScope);
    DatabaseStorageSnapshot merged = incoming;
    int existingIdx = -1;
    for (int i = 0; i < int(list.size()); ++i) {
        if (cacheKey(list.at(i).profileId, list.at(i).databaseScope) == key) {
            existingIdx = i;
            break;
        }
    }
    if (existingIdx >= 0) {
        // Lightweight summaryOnly probes must not wipe out cached table-level breakdown.
        if (merged.summaryOnly && merged.tables.isEmpty() && !list.at(existingIdx).tables.isEmpty())
            merged.tables = list.at(existingIdx).tables;
        if (merged.databases.isEmpty() && !list.at(existingIdx).databases.isEmpty())
            merged.databases = list.at(existingIdx).databases;
        list[existingIdx] = merged;
    } else {
        list.append(merged);
    }
    if (int(list.size()) > kMaxLatestSnapshots) {
        std::sort(list.begin(), list.end(), [](const DatabaseStorageSnapshot &a, const DatabaseStorageSnapshot &b) {
            return a.capturedAtMs > b.capturedAtMs;
        });
        list.resize(kMaxLatestSnapshots);
    }
    QJsonArray arr;
    for (int i = 0; i < int(list.size()); ++i)
        arr.append(snapshotToCacheJson(list.at(i)));
    LocalStore store(storePath);
    store.putDocument(QLatin1String(kLatestSnapshotsDocKey),
                      QJsonDocument(QJsonObject{{QStringLiteral("snapshots"), arr}}).toJson(QJsonDocument::Compact));
}

qint64 toNonNegInt(const QVariant &v) {
    bool ok = false;
    const qlonglong n = v.toLongLong(&ok);
    if (ok)
        return n >= 0 ? qint64(n) : 0;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d) && d >= 0.0) ? qint64(d) : 0;
}

void addMemoryItem(DatabaseStorageSnapshot &snap,
                   const QString &name,
                   qint64 usedBytes,
                   qint64 limitBytes = -1,
                   double usagePercent = -1.0,
                   const QString &detail = {}) {
    StorageUsageItem item;
    item.kind = StorageBreakdownKind::Memory;
    item.name = name;
    item.totalBytes = usedBytes;
    item.limitBytes = limitBytes;
    item.usagePercent = usagePercent;
    item.detail = detail;
    snap.memoryItems.append(item);
}

QString sqlLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString historyKey(const QString &profileId, const QString &databaseScope) {
    return profileId.trimmed() + QLatin1Char('\n') + databaseScope.trimmed();
}

QueryLimits storageQueryLimits() {
    QueryLimits lim;
    lim.maxRows = 500;
    lim.maxCellBytes = 65536;
    lim.maxBytes = 8 * 1024 * 1024;
    return lim;
}

QueryResult safeQuery(Database &db, const QString &sql, const Cancellation &cancel, QString *errOut = nullptr) {
    QueryResult qr;
    if (cancel && cancel->load()) {
        qr.cancelled = true;
        return qr;
    }
    try {
        qr = db.execute(sql, storageQueryLimits(), cancel);
        if (errOut && !qr.error.isEmpty())
            *errOut = qr.error;
    } catch (const std::exception &ex) {
        qr.error = QString::fromUtf8(ex.what());
        if (errOut)
            *errOut = qr.error;
    }
    return qr;
}

void sortByTotalDesc(QVector<StorageUsageItem> &items) {
    std::stable_sort(items.begin(), items.end(), [](const StorageUsageItem &a, const StorageUsageItem &b) {
        return a.totalBytes > b.totalBytes;
    });
    if (int(items.size()) > kMaxTopItems)
        items.resize(kMaxTopItems);
}

void collectMySqlStorage(Database &db,
                         const ConnectionProfile &profile,
                         const QString &dbScope,
                         bool summaryOnly,
                         const Cancellation &cancel,
                         DatabaseStorageSnapshot &snap) {
    const QString dbFilter = dbScope.trimmed().isEmpty()
                                 ? QStringLiteral("TABLE_SCHEMA NOT IN ('information_schema','performance_schema','mysql','sys')")
                                 : QStringLiteral("TABLE_SCHEMA = %1").arg(sqlLit(dbScope.trimmed()));
    const QString dbSql = QStringLiteral(
                              "SELECT TABLE_SCHEMA, "
                              "COALESCE(SUM(COALESCE(DATA_LENGTH,0)),0), "
                              "COALESCE(SUM(COALESCE(INDEX_LENGTH,0)),0), "
                              "COALESCE(SUM(COALESCE(DATA_FREE,0)),0), "
                              "COUNT(*) "
                              "FROM information_schema.TABLES WHERE %1 "
                              "GROUP BY TABLE_SCHEMA "
                              "ORDER BY (COALESCE(SUM(COALESCE(DATA_LENGTH,0)),0)+COALESCE(SUM(COALESCE(INDEX_LENGTH,0)),0)) DESC "
                              "LIMIT 200")
                              .arg(dbFilter);
    QString err;
    const auto dbRes = safeQuery(db, dbSql, cancel, &err);
    if (!err.isEmpty()) {
        snap.error = err;
        return;
    }
    for (int i = 0; i < int(dbRes.rows.size()); ++i) {
        const auto &r = dbRes.rows.at(i);
        StorageUsageItem item;
        item.kind = StorageBreakdownKind::Database;
        item.database = r.value(0).toString();
        item.name = item.database;
        item.dataBytes = toNonNegInt(r.value(1));
        item.indexBytes = toNonNegInt(r.value(2));
        item.freeBytes = toNonNegInt(r.value(3));
        item.totalBytes = item.dataBytes + item.indexBytes;
        item.detail = quesail::trText(QStringLiteral("%1 张表")).arg(toNonNegInt(r.value(4)));
        snap.dataBytes += item.dataBytes;
        snap.indexBytes += item.indexBytes;
        snap.freeBytes += item.freeBytes;
        snap.totalBytes += item.totalBytes;
        snap.databases.append(item);
    }

    if (!summaryOnly && !(cancel && cancel->load())) {
        const QString tblSql = QStringLiteral(
                                   "SELECT TABLE_SCHEMA, TABLE_NAME, "
                                   "COALESCE(DATA_LENGTH,0), COALESCE(INDEX_LENGTH,0), "
                                   "COALESCE(DATA_FREE,0), COALESCE(TABLE_ROWS,0), COALESCE(ENGINE,'') "
                                   "FROM information_schema.TABLES WHERE %1 "
                                   "ORDER BY (COALESCE(DATA_LENGTH,0)+COALESCE(INDEX_LENGTH,0)) DESC "
                                   "LIMIT 200")
                                   .arg(dbFilter);
        const auto tblRes = safeQuery(db, tblSql, cancel);
        if (tblRes.error.isEmpty()) {
            for (int i = 0; i < int(tblRes.rows.size()); ++i) {
                const auto &r = tblRes.rows.at(i);
                StorageUsageItem item;
                item.kind = StorageBreakdownKind::Table;
                item.database = r.value(0).toString();
                item.name = r.value(1).toString();
                item.dataBytes = toNonNegInt(r.value(2));
                item.indexBytes = toNonNegInt(r.value(3));
                item.freeBytes = toNonNegInt(r.value(4));
                item.totalBytes = item.dataBytes + item.indexBytes;
                item.estimatedRows = toNonNegInt(r.value(5));
                item.detail = r.value(6).toString();
                snap.tables.append(item);
            }
        } else {
            snap.partial = true;
            snap.warnings.append(quesail::trText(QStringLiteral("读取表级空间失败：%1")).arg(tblRes.error));
        }
    }

    // Best-effort Binlog check (requires REPLICATION CLIENT / SUPER on MySQL).
    if (!(cancel && cancel->load()) &&
        (profile.driver == DatabaseKind::MySQL || profile.driver == DatabaseKind::MariaDB ||
         profile.driver == DatabaseKind::PolarDbMySql || profile.driver == DatabaseKind::GreatSql)) {
        const auto binRes = safeQuery(db, QStringLiteral("SHOW BINARY LOGS"), cancel);
        if (binRes.error.isEmpty() && !binRes.rows.isEmpty()) {
            qint64 binTotal = 0;
            for (int i = 0; i < int(binRes.rows.size()); ++i)
                binTotal += toNonNegInt(binRes.rows.at(i).value(1));
            StorageUsageItem logItem;
            logItem.kind = StorageBreakdownKind::Log;
            logItem.name = QStringLiteral("Binlog");
            logItem.totalBytes = binTotal;
            logItem.detail = quesail::trText(QStringLiteral("%1 个日志文件")).arg(int(binRes.rows.size()));
            snap.logs.append(logItem);
            snap.logBytes += binTotal;
            snap.totalBytes += binTotal;
        }
    }

    detail::collectMySqlMemory(db, summaryOnly, cancel, snap);
}

void collectPostgresStorage(Database &db,
                            const ConnectionProfile &profile,
                            const QString &dbScope,
                            const QString &schemaScope,
                            bool summaryOnly,
                            const Cancellation &cancel,
                            DatabaseStorageSnapshot &snap) {
    QString err;
    const QString dbSql = QStringLiteral(
        "SELECT d.datname, pg_catalog.pg_database_size(d.oid)::bigint "
        "FROM pg_catalog.pg_database d "
        "WHERE NOT d.datistemplate "
        "ORDER BY 2 DESC LIMIT 200");
    const auto dbRes = safeQuery(db, dbSql, cancel, &err);
    if (!err.isEmpty()) {
        snap.error = err;
        return;
    }
    for (int i = 0; i < int(dbRes.rows.size()); ++i) {
        const auto &r = dbRes.rows.at(i);
        const QString name = r.value(0).toString();
        const qint64 bytes = toNonNegInt(r.value(1));
        StorageUsageItem item;
        item.kind = StorageBreakdownKind::Database;
        item.database = name;
        item.name = name;
        item.totalBytes = bytes;
        snap.databases.append(item);
        if (dbScope.trimmed().isEmpty() || name.compare(dbScope.trimmed(), Qt::CaseInsensitive) == 0)
            snap.totalBytes += bytes;
    }

    if (!summaryOnly && !(cancel && cancel->load())) {
        const QString schFilter = schemaScope.trimmed().isEmpty()
            ? QStringLiteral("n.nspname NOT IN ('pg_catalog','information_schema') AND n.nspname NOT LIKE 'pg_toast%' AND n.nspname NOT LIKE 'pg_temp_%'")
            : QStringLiteral("n.nspname = %1").arg(sqlLit(schemaScope.trimmed()));
        const QString tblSql = QStringLiteral(
                                   "SELECT n.nspname, c.relname, "
                                   "pg_catalog.pg_relation_size(c.oid)::bigint, "
                                   "pg_catalog.pg_indexes_size(c.oid)::bigint, "
                                   "pg_catalog.pg_total_relation_size(c.oid)::bigint, "
                                   "GREATEST(c.reltuples, 0)::bigint "
                                   "FROM pg_catalog.pg_class c "
                                   "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                   "WHERE c.relkind IN ('r','p','m') AND %1 "
                                   "ORDER BY 5 DESC LIMIT 200")
                                   .arg(schFilter);
        const auto tblRes = safeQuery(db, tblSql, cancel);
        if (tblRes.error.isEmpty()) {
            const QString curDb = dbScope.trimmed().isEmpty() ? profile.database : dbScope.trimmed();
            for (int i = 0; i < int(tblRes.rows.size()); ++i) {
                const auto &r = tblRes.rows.at(i);
                StorageUsageItem item;
                item.kind = StorageBreakdownKind::Table;
                item.database = curDb;
                item.schema = r.value(0).toString();
                item.name = r.value(1).toString();
                item.dataBytes = toNonNegInt(r.value(2));
                item.indexBytes = toNonNegInt(r.value(3));
                item.totalBytes = toNonNegInt(r.value(4));
                item.estimatedRows = toNonNegInt(r.value(5));
                snap.dataBytes += item.dataBytes;
                snap.indexBytes += item.indexBytes;
                snap.tables.append(item);
            }
        } else {
            snap.partial = true;
            snap.warnings.append(quesail::trText(QStringLiteral("读取表级空间失败：%1")).arg(tblRes.error));
        }

        const auto tsRes = safeQuery(db,
                                     QStringLiteral("SELECT spcname, pg_catalog.pg_tablespace_size(oid)::bigint "
                                                    "FROM pg_catalog.pg_tablespace ORDER BY 2 DESC LIMIT 100"),
                                     cancel);
        if (tsRes.error.isEmpty()) {
            for (int i = 0; i < int(tsRes.rows.size()); ++i) {
                StorageUsageItem ts;
                ts.kind = StorageBreakdownKind::Tablespace;
                ts.name = tsRes.rows.at(i).value(0).toString();
                ts.totalBytes = toNonNegInt(tsRes.rows.at(i).value(1));
                snap.tablespaces.append(ts);
            }
        }
    }

    // Best-effort WAL directory size (may require superuser / pg_monitor).
    if (!(cancel && cancel->load()) && profile.driver != DatabaseKind::CockroachDb) {
        const auto walRes = safeQuery(db, QStringLiteral("SELECT COALESCE(SUM(size),0)::bigint, COUNT(*) FROM pg_catalog.pg_ls_waldir()"), cancel);
        if (walRes.error.isEmpty() && !walRes.rows.isEmpty()) {
            const qint64 walBytes = toNonNegInt(walRes.rows.at(0).value(0));
            StorageUsageItem wal;
            wal.kind = StorageBreakdownKind::Log;
            wal.name = QStringLiteral("WAL");
            wal.totalBytes = walBytes;
            wal.detail = quesail::trText(QStringLiteral("%1 个 WAL 段文件")).arg(toNonNegInt(walRes.rows.at(0).value(1)));
            snap.logs.append(wal);
            snap.logBytes += walBytes;
        }
    }

    detail::collectPostgresMemory(db, summaryOnly, cancel, snap);
}

void collectOracleFamilyStorage(Database &db,
                                  DatabaseKind driver,
                                  const QString &schemaScope,
                                  bool summaryOnly,
                                  const Cancellation &cancel,
                                  DatabaseStorageSnapshot &snap) {
    // Tablespaces & utilization % (DBA view with graceful fallback).
    const QString tsSql = QStringLiteral(
        "SELECT d.tablespace_name, "
        "NVL(d.total_bytes, 0), "
        "NVL(f.free_bytes, 0), "
        "NVL(d.max_bytes, 0) "
        "FROM (SELECT tablespace_name, SUM(bytes) total_bytes, "
        "             SUM(CASE WHEN autoextensible='YES' AND maxbytes>bytes THEN maxbytes ELSE bytes END) max_bytes "
        "      FROM DBA_DATA_FILES GROUP BY tablespace_name) d "
        "LEFT JOIN (SELECT tablespace_name, SUM(bytes) free_bytes FROM DBA_FREE_SPACE GROUP BY tablespace_name) f "
        "  ON f.tablespace_name = d.tablespace_name "
        "ORDER BY (NVL(d.total_bytes,0)-NVL(f.free_bytes,0)) DESC");
    const auto tsRes = safeQuery(db, tsSql, cancel);
    if (tsRes.error.isEmpty() && !tsRes.rows.isEmpty()) {
        for (int i = 0; i < int(tsRes.rows.size()); ++i) {
            const auto &r = tsRes.rows.at(i);
            const qint64 alloc = toNonNegInt(r.value(1));
            const qint64 freeB = toNonNegInt(r.value(2));
            const qint64 maxB = toNonNegInt(r.value(3));
            const qint64 used = qMax<qint64>(0, alloc - freeB);
            const qint64 denom = maxB > 0 ? maxB : alloc;
            StorageUsageItem ts;
            ts.kind = StorageBreakdownKind::Tablespace;
            ts.name = r.value(0).toString();
            ts.totalBytes = used;
            ts.freeBytes = freeB;
            ts.limitBytes = denom;
            if (denom > 0)
                ts.usagePercent = double(used) * 100.0 / double(denom);
            snap.totalBytes += used;
            snap.freeBytes += freeB;
            if (ts.usagePercent > snap.maxUsagePercent) {
                snap.maxUsagePercent = ts.usagePercent;
                snap.maxLimitBytes = denom;
                snap.maxUsageLabel = ts.name;
            }
            snap.tablespaces.append(ts);
        }
    } else {
        snap.partial = true;
        if (!tsRes.error.isEmpty())
            snap.warnings.append(quesail::trText(QStringLiteral("无 DBA_DATA_FILES 权限，已降级读取：%1")).arg(tsRes.error));
    }

    if (!summaryOnly && !(cancel && cancel->load())) {
        const QString ownerFilter = schemaScope.trimmed().isEmpty()
            ? QStringLiteral("owner NOT IN ('SYS','SYSTEM','CTXSYS','MDSYS','XDB','OUTLN',"
                             "'AUDSYS','VECSYS','WMSYS','DBSNMP','OJVMSYS','ORDSYS','DVSYS',"
                             "'LBACSYS','GSMADMIN_INTERNAL','APPQOSSYS','DBSFWUSER','GGSYS',"
                             "'SYSBACKUP','SYSDG','SYSKM','SYSRAC','SYS$UMF')")
            : QStringLiteral("owner = %1").arg(sqlLit(schemaScope.trimmed()));
        const QString ownerSql = QStringLiteral(
                                     "SELECT owner, SUM(bytes) FROM DBA_SEGMENTS WHERE %1 GROUP BY owner ORDER BY 2 DESC")
                                     .arg(ownerFilter);
        const auto ownerRes = safeQuery(db, ownerSql, cancel);
        if (ownerRes.error.isEmpty()) {
            for (int i = 0; i < int(ownerRes.rows.size()) && i < 200; ++i) {
                StorageUsageItem item;
                item.kind = StorageBreakdownKind::Schema;
                item.schema = ownerRes.rows.at(i).value(0).toString();
                item.name = item.schema;
                item.totalBytes = toNonNegInt(ownerRes.rows.at(i).value(1));
                snap.databases.append(item);
            }
        }
        QString segSql = QStringLiteral(
                             "SELECT owner, segment_name, segment_type, SUM(bytes) "
                             "FROM DBA_SEGMENTS WHERE %1 AND segment_type LIKE 'TABLE%' "
                             "GROUP BY owner, segment_name, segment_type ORDER BY 4 DESC")
                             .arg(ownerFilter);
        auto segRes = safeQuery(db, segSql, cancel);
        if (!segRes.error.isEmpty()) {
            segRes = safeQuery(db,
                               QStringLiteral("SELECT USER, segment_name, segment_type, SUM(bytes) "
                                              "FROM USER_SEGMENTS GROUP BY segment_name, segment_type ORDER BY 4 DESC"),
                               cancel);
        }
        if (segRes.error.isEmpty()) {
            for (int i = 0; i < int(segRes.rows.size()) && i < 200; ++i) {
                const auto &r = segRes.rows.at(i);
                StorageUsageItem item;
                item.kind = StorageBreakdownKind::Table;
                item.schema = r.value(0).toString();
                item.name = r.value(1).toString();
                item.totalBytes = toNonNegInt(r.value(3));
                item.dataBytes = item.totalBytes;
                item.detail = r.value(2).toString();
                snap.dataBytes += item.totalBytes;
                snap.tables.append(item);
                if (snap.totalBytes == 0)
                    snap.totalBytes += item.totalBytes;
            }
        }
    }

    detail::collectOracleFamilyMemory(db, driver, cancel, snap);
}

void collectSqlServerStorage(Database &db,
                             const QString &dbScope,
                             bool summaryOnly,
                             const Cancellation &cancel,
                             DatabaseStorageSnapshot &snap) {
    const QString fileSql = QStringLiteral(
        "SELECT DB_NAME(database_id), name, type_desc, "
        "CAST(size AS BIGINT) * 8192, "
        "CASE WHEN max_size > 0 THEN CAST(max_size AS BIGINT) * 8192 ELSE -1 END "
        "FROM sys.master_files ORDER BY 4 DESC");
    auto fileRes = safeQuery(db, fileSql, cancel);
    if (!fileRes.error.isEmpty()) {
        fileRes = safeQuery(db,
                            QStringLiteral("SELECT DB_NAME(), name, type_desc, "
                                           "CAST(size AS BIGINT) * 8192, "
                                           "CASE WHEN max_size > 0 THEN CAST(max_size AS BIGINT) * 8192 ELSE -1 END "
                                           "FROM sys.database_files ORDER BY 4 DESC"),
                            cancel);
    }
    if (!fileRes.error.isEmpty()) {
        snap.error = fileRes.error;
        return;
    }
    QHash<QString, qint64> dbTotals;
    for (int i = 0; i < int(fileRes.rows.size()); ++i) {
        const auto &r = fileRes.rows.at(i);
        const QString dbName = r.value(0).toString();
        const QString fileName = r.value(1).toString();
        const QString typeDesc = r.value(2).toString();
        const qint64 bytes = toNonNegInt(r.value(3));
        const qint64 maxBytes = r.value(4).toLongLong();
        dbTotals[dbName] += bytes;
        if (dbScope.trimmed().isEmpty() || dbName.compare(dbScope.trimmed(), Qt::CaseInsensitive) == 0)
            snap.totalBytes += bytes;

        StorageUsageItem item;
        item.database = dbName;
        item.name = fileName;
        item.totalBytes = bytes;
        item.limitBytes = maxBytes;
        if (maxBytes > 0)
            item.usagePercent = double(bytes) * 100.0 / double(maxBytes);
        item.detail = dbName + QStringLiteral(" · ") + typeDesc;
        if (typeDesc.compare(QLatin1String("LOG"), Qt::CaseInsensitive) == 0) {
            item.kind = StorageBreakdownKind::Log;
            snap.logBytes += bytes;
            snap.logs.append(item);
        } else {
            item.kind = StorageBreakdownKind::Tablespace;
            snap.tablespaces.append(item);
        }
        if (item.usagePercent > snap.maxUsagePercent) {
            snap.maxUsagePercent = item.usagePercent;
            snap.maxLimitBytes = maxBytes;
            snap.maxUsageLabel = fileName;
        }
    }
    for (auto it = dbTotals.cbegin(); it != dbTotals.cend(); ++it) {
        StorageUsageItem d;
        d.kind = StorageBreakdownKind::Database;
        d.database = it.key();
        d.name = it.key();
        d.totalBytes = it.value();
        snap.databases.append(d);
    }
    sortByTotalDesc(snap.databases);

    if (!summaryOnly && !(cancel && cancel->load())) {
        const QString tblSql = QStringLiteral(
            "SELECT TOP 200 s.name, t.name, "
            "SUM(CASE WHEN i.index_id IN (0,1) THEN a.used_pages ELSE 0 END) * 8192, "
            "SUM(CASE WHEN i.index_id > 1 THEN a.used_pages ELSE 0 END) * 8192, "
            "SUM(a.total_pages) * 8192, "
            "MAX(p.rows) "
            "FROM sys.tables t "
            "JOIN sys.schemas s ON s.schema_id = t.schema_id "
            "JOIN sys.indexes i ON i.object_id = t.object_id "
            "JOIN sys.partitions p ON p.object_id = i.object_id AND p.index_id = i.index_id "
            "JOIN sys.allocation_units a ON a.container_id = p.partition_id "
            "GROUP BY s.name, t.name ORDER BY 5 DESC");
        const auto tblRes = safeQuery(db, tblSql, cancel);
        if (tblRes.error.isEmpty()) {
            for (int i = 0; i < int(tblRes.rows.size()); ++i) {
                const auto &r = tblRes.rows.at(i);
                StorageUsageItem item;
                item.kind = StorageBreakdownKind::Table;
                item.schema = r.value(0).toString();
                item.name = r.value(1).toString();
                item.dataBytes = toNonNegInt(r.value(2));
                item.indexBytes = toNonNegInt(r.value(3));
                item.totalBytes = toNonNegInt(r.value(4));
                item.estimatedRows = toNonNegInt(r.value(5));
                snap.dataBytes += item.dataBytes;
                snap.indexBytes += item.indexBytes;
                snap.tables.append(item);
            }
        }
    }

    detail::collectSqlServerMemory(db, cancel, snap);
}

void collectClickHouseStorage(Database &db,
                              const QString &dbScope,
                              bool summaryOnly,
                              const Cancellation &cancel,
                              DatabaseStorageSnapshot &snap) {
    const QString where = dbScope.trimmed().isEmpty()
        ? QStringLiteral("active")
        : QStringLiteral("active AND database = %1").arg(sqlLit(dbScope.trimmed()));
    QString err;
    const auto dbRes = safeQuery(db,
                                 QStringLiteral("SELECT database, sum(bytes_on_disk), sum(rows) "
                                                "FROM system.parts WHERE %1 GROUP BY database ORDER BY 2 DESC LIMIT 200")
                                     .arg(where),
                                 cancel, &err);
    if (!err.isEmpty()) {
        snap.error = err;
        return;
    }
    for (int i = 0; i < int(dbRes.rows.size()); ++i) {
        const auto &r = dbRes.rows.at(i);
        StorageUsageItem item;
        item.kind = StorageBreakdownKind::Database;
        item.database = r.value(0).toString();
        item.name = item.database;
        item.totalBytes = toNonNegInt(r.value(1));
        item.dataBytes = item.totalBytes;
        item.estimatedRows = toNonNegInt(r.value(2));
        snap.dataBytes += item.totalBytes;
        snap.totalBytes += item.totalBytes;
        snap.databases.append(item);
    }
    if (!summaryOnly && !(cancel && cancel->load())) {
        const auto tblRes = safeQuery(db,
                                      QStringLiteral("SELECT database, table, sum(bytes_on_disk), sum(rows), count() "
                                                     "FROM system.parts WHERE %1 GROUP BY database, table ORDER BY 3 DESC LIMIT 200")
                                          .arg(where),
                                      cancel);
        if (tblRes.error.isEmpty()) {
            for (int i = 0; i < int(tblRes.rows.size()); ++i) {
                const auto &r = tblRes.rows.at(i);
                StorageUsageItem item;
                item.kind = StorageBreakdownKind::Table;
                item.database = r.value(0).toString();
                item.name = r.value(1).toString();
                item.totalBytes = toNonNegInt(r.value(2));
                item.dataBytes = item.totalBytes;
                item.estimatedRows = toNonNegInt(r.value(3));
                item.detail = quesail::trText(QStringLiteral("%1 个活跃分片")).arg(toNonNegInt(r.value(4)));
                snap.tables.append(item);
            }
        }
    }

    detail::collectClickHouseMemory(db, cancel, snap);
}

void collectRedisStorage(Database &db, const Cancellation &cancel, DatabaseStorageSnapshot &snap) {
    RedisOperationRequest req;
    req.operation = RedisOperation::Info;
    const auto res = db.redisOperation(req, storageQueryLimits(), cancel);
    if (!res.error.isEmpty()) {
        snap.error = res.error;
        return;
    }
    qint64 maxMem = -1;
    qint64 totalSysMem = -1;
    qint64 usedMem = 0;
    qint64 usedRss = -1;
    qint64 usedPeak = -1;
    qint64 aofSize = 0;
    QString fragRatio;
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const QString metric = res.rows.at(i).value(1).toString();
        const QString val = res.rows.at(i).value(2).toString();
        if (metric == QLatin1String("used_memory"))
            usedMem = qMax(usedMem, toNonNegInt(val));
        else if (metric == QLatin1String("maxmemory"))
            maxMem = qMax<qint64>(maxMem, toNonNegInt(val));
        else if (metric == QLatin1String("total_system_memory"))
            totalSysMem = qMax<qint64>(totalSysMem, toNonNegInt(val));
        else if (metric == QLatin1String("used_memory_rss"))
            usedRss = qMax<qint64>(usedRss, toNonNegInt(val));
        else if (metric == QLatin1String("used_memory_peak"))
            usedPeak = qMax<qint64>(usedPeak, toNonNegInt(val));
        else if (metric == QLatin1String("aof_current_size"))
            aofSize = qMax(aofSize, toNonNegInt(val));
        else if (metric == QLatin1String("mem_fragmentation_ratio"))
            fragRatio = val;
    }
    snap.totalBytes = usedMem;
    snap.dataBytes = usedMem;
    const qint64 memLimit = maxMem > 0 ? maxMem : totalSysMem;
    const double memPct = memLimit > 0 ? double(usedMem) * 100.0 / double(memLimit) : -1.0;
    snap.memoryUsedBytes = usedMem;
    snap.memoryLimitBytes = memLimit > 0 ? memLimit : -1;
    snap.memoryUsagePercent = memPct;
    snap.memoryLabel = maxMem > 0
                           ? QStringLiteral("used_memory / maxmemory")
                           : QStringLiteral("used_memory / 系统内存");
    // Leave snap.maxUsagePercent = -1.0 on Redis so memory % isn't double-reported as tablespace + memory.
    addMemoryItem(snap, QStringLiteral("used_memory"), usedMem, memLimit > 0 ? memLimit : -1, memPct,
                  fragRatio.isEmpty() ? QString{}
                                      : quesail::trText(QStringLiteral("碎片率 %1")).arg(fragRatio));
    if (usedRss >= 0)
        addMemoryItem(snap, QStringLiteral("used_memory_rss"), usedRss, memLimit > 0 ? memLimit : -1, -1.0,
                      quesail::trText(QStringLiteral("操作系统常驻集大小")));
    if (usedPeak >= 0)
        addMemoryItem(snap, QStringLiteral("used_memory_peak"), usedPeak, memLimit > 0 ? memLimit : -1, -1.0,
                      quesail::trText(QStringLiteral("历史峰值")));
    if (maxMem > 0)
        addMemoryItem(snap, QStringLiteral("maxmemory"), maxMem, -1, -1.0,
                      quesail::trText(QStringLiteral("配置上限")));

    StorageUsageItem mem;
    mem.kind = StorageBreakdownKind::Tablespace;
    mem.name = QStringLiteral("used_memory");
    mem.totalBytes = usedMem;
    mem.limitBytes = memLimit;
    mem.usagePercent = memPct;
    snap.tablespaces.append(mem);

    if (aofSize > 0) {
        StorageUsageItem aof;
        aof.kind = StorageBreakdownKind::Log;
        aof.name = QStringLiteral("AOF");
        aof.totalBytes = aofSize;
        aof.detail = QStringLiteral("aof_current_size");
        snap.logs.append(aof);
        snap.logBytes += aofSize;
    }
}

void collectFileDbStorage(Database &db,
                          const ConnectionProfile &profile,
                          const Cancellation &cancel,
                          DatabaseStorageSnapshot &snap) {
    const QFileInfo fi(profile.database);
    const qint64 fileSize = fi.exists() ? fi.size() : 0;
    snap.totalBytes = fileSize;
    snap.dataBytes = fileSize;
    qint64 sqlitePageSize = 4096;
    if (profile.driver == DatabaseKind::SQLite) {
        const auto pc = safeQuery(db, QStringLiteral("PRAGMA page_count"), cancel);
        const auto ps = safeQuery(db, QStringLiteral("PRAGMA page_size"), cancel);
        const auto fl = safeQuery(db, QStringLiteral("PRAGMA freelist_count"), cancel);
        sqlitePageSize = (!ps.rows.isEmpty()) ? toNonNegInt(ps.rows.at(0).value(0)) : 4096;
        const qint64 pageCount = (!pc.rows.isEmpty()) ? toNonNegInt(pc.rows.at(0).value(0)) : 0;
        const qint64 freelist = (!fl.rows.isEmpty()) ? toNonNegInt(fl.rows.at(0).value(0)) : 0;
        snap.freeBytes = freelist * sqlitePageSize;
        if (pageCount > 0 && fileSize == 0)
            snap.totalBytes = pageCount * sqlitePageSize;
    }
    detail::collectFileDbMemory(db, profile, sqlitePageSize, cancel, snap);
    StorageUsageItem dbItem;
    dbItem.kind = StorageBreakdownKind::Database;
    dbItem.database = fi.fileName().isEmpty() ? profile.database : fi.fileName();
    dbItem.name = dbItem.database;
    dbItem.totalBytes = snap.totalBytes;
    dbItem.freeBytes = snap.freeBytes;
    snap.databases.append(dbItem);
}

QJsonObject entryToJson(const StoredStorageHistoryEntry &e) {
    return QJsonObject{
        {QStringLiteral("profileId"), e.profileId},
        {QStringLiteral("databaseScope"), e.databaseScope},
        {QStringLiteral("lastCapturedAtMs"), double(e.lastCapturedAtMs)},
        {QStringLiteral("lastTotalBytes"), double(e.lastTotalBytes)},
        {QStringLiteral("lastNotifiedAtMs"), double(e.lastNotifiedAtMs)},
        {QStringLiteral("lastNotifiedSeverity"), int(e.lastNotifiedSeverity)},
        {QStringLiteral("lastNotifiedBytes"), double(e.lastNotifiedBytes)},
        {QStringLiteral("mutedUntilMs"), double(e.mutedUntilMs)},
    };
}

StoredStorageHistoryEntry entryFromJson(const QJsonObject &o) {
    StoredStorageHistoryEntry e;
    e.profileId = o.value(QStringLiteral("profileId")).toString();
    e.databaseScope = o.value(QStringLiteral("databaseScope")).toString();
    e.lastCapturedAtMs = qint64(o.value(QStringLiteral("lastCapturedAtMs")).toDouble());
    e.lastTotalBytes = qint64(o.value(QStringLiteral("lastTotalBytes")).toDouble());
    e.lastNotifiedAtMs = qint64(o.value(QStringLiteral("lastNotifiedAtMs")).toDouble());
    e.lastNotifiedSeverity = static_cast<StorageAlertSeverity>(
        qBound(0, o.value(QStringLiteral("lastNotifiedSeverity")).toInt(), 2));
    e.lastNotifiedBytes = qint64(o.value(QStringLiteral("lastNotifiedBytes")).toDouble());
    e.mutedUntilMs = qint64(o.value(QStringLiteral("mutedUntilMs")).toDouble());
    return e;
}

void saveHistoryMap(const QString &storePath, const QHash<QString, StoredStorageHistoryEntry> &map) {
    if (storePath.isEmpty())
        return;
    QJsonArray arr;
    for (auto it = map.cbegin(); it != map.cend(); ++it)
        arr.append(entryToJson(it.value()));
    const QJsonObject root{{QStringLiteral("version"), 1}, {QStringLiteral("entries"), arr}};
    LocalStore store(storePath);
    store.putDocument(QLatin1String(kHistoryDocKey), QJsonDocument(root).toJson(QJsonDocument::Compact));
}

} // namespace

namespace detail {
void collectFileDbStorageSnapshot(Database &db,
                                  const ConnectionProfile &profile,
                                  const Cancellation &cancel,
                                  DatabaseStorageSnapshot &snap) {
    collectFileDbStorage(db, profile, cancel, snap);
}
} // namespace detail

QJsonObject storageAlertPolicyToJson(const StorageAlertPolicy &p) {
    return QJsonObject{
        {QStringLiteral("enabled"), p.enabled},
        {QStringLiteral("autoProbeOnConnect"), p.autoProbeOnConnect},
        {QStringLiteral("probeProductionConnections"), p.probeProductionConnections},
        {QStringLiteral("periodicProbeMinutes"), p.periodicProbeMinutes},
        {QStringLiteral("warnTotalGiB"), double(p.warnTotalGiB)},
        {QStringLiteral("criticalTotalGiB"), double(p.criticalTotalGiB)},
        {QStringLiteral("warnUsagePercent"), p.warnUsagePercent},
        {QStringLiteral("criticalUsagePercent"), p.criticalUsagePercent},
        {QStringLiteral("warnMemoryPercent"), p.warnMemoryPercent},
        {QStringLiteral("criticalMemoryPercent"), p.criticalMemoryPercent},
        {QStringLiteral("spikeDeltaGiB"), double(p.spikeDeltaGiB)},
        {QStringLiteral("spikeDeltaPercent"), p.spikeDeltaPercent},
        {QStringLiteral("cooldownHours"), p.cooldownHours},
    };
}

StorageAlertPolicy storageAlertPolicyFromJson(const QJsonObject &o) {
    StorageAlertPolicy p;
    if (o.isEmpty())
        return p;
    p.enabled = o.value(QStringLiteral("enabled")).toBool(true);
    p.autoProbeOnConnect = o.value(QStringLiteral("autoProbeOnConnect")).toBool(true);
    p.probeProductionConnections = o.value(QStringLiteral("probeProductionConnections")).toBool(false);
    p.periodicProbeMinutes = qBound(0, o.value(QStringLiteral("periodicProbeMinutes")).toInt(0), 1440);
    p.warnTotalGiB = qBound<qint64>(qint64(1), qint64(o.value(QStringLiteral("warnTotalGiB")).toDouble(100)), qint64(102400));
    p.criticalTotalGiB = qBound<qint64>(p.warnTotalGiB, qint64(o.value(QStringLiteral("criticalTotalGiB")).toDouble(300)), qint64(204800));
    p.warnUsagePercent = qBound(10, o.value(QStringLiteral("warnUsagePercent")).toInt(80), 99);
    p.criticalUsagePercent = qBound(p.warnUsagePercent, o.value(QStringLiteral("criticalUsagePercent")).toInt(90), 100);
    p.warnMemoryPercent = qBound(10, o.value(QStringLiteral("warnMemoryPercent")).toInt(80), 99);
    p.criticalMemoryPercent = qBound(p.warnMemoryPercent, o.value(QStringLiteral("criticalMemoryPercent")).toInt(90), 100);
    p.spikeDeltaGiB = qBound<qint64>(qint64(1), qint64(o.value(QStringLiteral("spikeDeltaGiB")).toDouble(20)), qint64(10240));
    p.spikeDeltaPercent = qBound(5, o.value(QStringLiteral("spikeDeltaPercent")).toInt(30), 1000);
    p.cooldownHours = qBound(1, o.value(QStringLiteral("cooldownHours")).toInt(24), 168);
    return p;
}

bool supportsDatabaseStorageUsage(DatabaseKind kind) {
    if (isNonDatabaseConnection(kind))
        return false;
    if (const auto manifest = EngineRegistry::instance().find(kind); manifest && manifest->capabilities.storageUsage)
        return true;
    return isMySqlFamily(kind) || isAnalyticalMySql(kind) ||
           usesNativePostgres(kind) || usesGaussCatalog(kind) || usesPostgresDatabaseCatalogJdbc(kind) ||
           usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::YashanDb ||
           kind == DatabaseKind::SQLServer || kind == DatabaseKind::ClickHouse ||
           isRedisFamily(kind) || kind == DatabaseKind::SQLite || kind == DatabaseKind::DuckDb;
}

QString formatUsageBytes(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    const double b = double(bytes);
    if (b < 1024.0)
        return QStringLiteral("%1 B").arg(bytes);
    if (b < 1024.0 * 1024.0)
        return QStringLiteral("%1 KB").arg(QString::number(b / 1024.0, 'f', 1));
    if (b < 1024.0 * 1024.0 * 1024.0)
        return QStringLiteral("%1 MB").arg(QString::number(b / (1024.0 * 1024.0), 'f', 1));
    if (b < 1024.0 * 1024.0 * 1024.0 * 1024.0)
        return QStringLiteral("%1 GB").arg(QString::number(b / (1024.0 * 1024.0 * 1024.0), 'f', 2));
    return QStringLiteral("%1 TB").arg(QString::number(b / (1024.0 * 1024.0 * 1024.0 * 1024.0), 'f', 2));
}

DatabaseStorageSnapshot collectDatabaseStorageUsage(const ConnectionProfile &profile,
                                                    const QString &databaseScope,
                                                    const QString &schemaScope,
                                                    bool summaryOnly,
                                                    const Cancellation &cancel) {
    DatabaseStorageSnapshot snap;
    snap.profileId = profile.id;
    snap.profileName = profile.name;
    snap.driver = profile.driver;
    snap.databaseScope = databaseScope.trimmed();
    snap.schemaScope = schemaScope.trimmed();
    snap.summaryOnly = summaryOnly;
    snap.capturedAtMs = QDateTime::currentMSecsSinceEpoch();

    if (!supportsDatabaseStorageUsage(profile.driver)) {
        snap.error = quesail::trText(QStringLiteral("当前数据库类型暂不支持空间占用探测"));
        return snap;
    }

    try {
        ConnectionProfile effective = profile;
        effective.advanced.initialSql.clear();
        effective.advanced.readTimeout = qMin(effective.advanced.readTimeout > 0 ? effective.advanced.readTimeout : 8, 8);
        effective.advanced.connectTimeout = qMin(effective.advanced.connectTimeout > 0 ? effective.advanced.connectTimeout : 6, 6);
        if (!snap.databaseScope.isEmpty()) {
            CatalogNode scope;
            scope.kind = QStringLiteral("database");
            scope.database = snap.databaseScope;
            scope.name = snap.databaseScope;
            effective = scopeDatabase(std::move(effective), scope);
        }
        auto db = connectDatabase(effective);
        if (!db) {
            snap.error = quesail::trText(QStringLiteral("无法建立数据库连接"));
            return snap;
        }
        bool handledByTrait = false;
        if (auto *inspector = db->asTrait<IStorageInspector>()) {
            StorageInspectionRequest req;
            req.profile = effective;
            req.databaseScope = snap.databaseScope;
            req.schemaScope = snap.schemaScope;
            req.summaryOnly = summaryOnly;
            handledByTrait = inspector->inspectStorageUsage(req, cancel, snap);
        }
        if (handledByTrait) {
            // Dispatched through the driver's IStorageInspector trait.
        } else if (isMySqlFamily(effective.driver) || isAnalyticalMySql(effective.driver)) {
            collectMySqlStorage(*db, effective, snap.databaseScope, summaryOnly, cancel, snap);
        } else if (usesNativePostgres(effective.driver) || usesGaussCatalog(effective.driver) ||
                   usesPostgresDatabaseCatalogJdbc(effective.driver)) {
            collectPostgresStorage(*db, effective, snap.databaseScope, snap.schemaScope, summaryOnly, cancel, snap);
        } else if (usesOracleSql(effective.driver) || effective.driver == DatabaseKind::Dameng ||
                   effective.driver == DatabaseKind::YashanDb) {
            collectOracleFamilyStorage(*db, effective.driver, snap.schemaScope, summaryOnly, cancel, snap);
        } else if (effective.driver == DatabaseKind::SQLServer) {
            collectSqlServerStorage(*db, snap.databaseScope, summaryOnly, cancel, snap);
        } else if (effective.driver == DatabaseKind::ClickHouse) {
            collectClickHouseStorage(*db, snap.databaseScope, summaryOnly, cancel, snap);
        } else if (isRedisFamily(effective.driver)) {
            collectRedisStorage(*db, cancel, snap);
        } else if (effective.driver == DatabaseKind::SQLite || effective.driver == DatabaseKind::DuckDb) {
            collectFileDbStorage(*db, effective, cancel, snap);
        }
        snap.cancelled = cancel && cancel->load();
    } catch (const std::exception &ex) {
        snap.error = QString::fromUtf8(ex.what());
        snap.cancelled = cancel && cancel->load();
    }
    sortByTotalDesc(snap.databases);
    sortByTotalDesc(snap.tables);
    sortByTotalDesc(snap.tablespaces);
    sortByTotalDesc(snap.logs);
    sortByTotalDesc(snap.memoryItems);
    return snap;
}

QHash<QString, StoredStorageHistoryEntry> loadStorageUsageHistory(const QString &storePath) {
    QHash<QString, StoredStorageHistoryEntry> out;
    if (storePath.isEmpty() || !QFileInfo::exists(storePath))
        return out;
    try {
        LocalStore store(storePath);
        const auto raw = store.document(QLatin1String(kHistoryDocKey));
        if (!raw)
            return out;
        const auto doc = QJsonDocument::fromJson(*raw);
        const QJsonArray arr = doc.object().value(QStringLiteral("entries")).toArray();
        for (int i = 0; i < int(arr.size()); ++i) {
            const auto entry = entryFromJson(arr.at(i).toObject());
            if (!entry.profileId.isEmpty())
                out.insert(historyKey(entry.profileId, entry.databaseScope), entry);
        }
    } catch (const std::exception &) {
    }
    return out;
}

QVector<DatabaseStorageSnapshot> loadLatestStorageSnapshots(const QString &storePath) {
    QVector<DatabaseStorageSnapshot> out;
    if (storePath.isEmpty() || !QFileInfo::exists(storePath))
        return out;
    try {
        LocalStore store(storePath);
        const auto raw = store.document(QLatin1String(kLatestSnapshotsDocKey));
        if (!raw)
            return out;
        const auto doc = QJsonDocument::fromJson(*raw);
        const QJsonArray arr = doc.object().value(QStringLiteral("snapshots")).toArray();
        for (int i = 0; i < int(arr.size()) && i < kMaxLatestSnapshots; ++i) {
            DatabaseStorageSnapshot snap = snapshotFromCacheJson(arr.at(i).toObject());
            if (!snap.profileId.isEmpty())
                out.append(std::move(snap));
        }
    } catch (const std::exception &) {
    }
    return out;
}

void recordStorageUsageSnapshot(const QString &storePath, DatabaseStorageSnapshot &snapshot) {
    if (storePath.isEmpty() || snapshot.profileId.isEmpty() || !snapshot.error.isEmpty() || snapshot.cancelled)
        return;
    try {
        auto map = loadStorageUsageHistory(storePath);
        const QString key = historyKey(snapshot.profileId, snapshot.databaseScope);
        StoredStorageHistoryEntry entry = map.value(key);
        if (entry.lastCapturedAtMs > 0 && entry.lastTotalBytes > 0) {
            snapshot.previousCapturedAtMs = entry.lastCapturedAtMs;
            snapshot.deltaBytes = snapshot.totalBytes - entry.lastTotalBytes;
            snapshot.deltaPercent = double(snapshot.deltaBytes) * 100.0 / double(entry.lastTotalBytes);
        }
        entry.profileId = snapshot.profileId;
        entry.databaseScope = snapshot.databaseScope;
        entry.lastCapturedAtMs = snapshot.capturedAtMs > 0 ? snapshot.capturedAtMs : QDateTime::currentMSecsSinceEpoch();
        entry.lastTotalBytes = snapshot.totalBytes;
        map.insert(key, entry);
        saveHistoryMap(storePath, map);
        saveLatestSnapshotCache(storePath, snapshot);
    } catch (const std::exception &) {
    }
}

void muteStorageAlertForProfile(const QString &storePath, const QString &profileId, qint64 muteUntilMs) {
    if (storePath.isEmpty() || profileId.isEmpty())
        return;
    try {
        auto map = loadStorageUsageHistory(storePath);
        bool touched = false;
        for (auto it = map.begin(); it != map.end(); ++it) {
            if (it.value().profileId == profileId) {
                it.value().mutedUntilMs = muteUntilMs;
                touched = true;
            }
        }
        if (!touched) {
            StoredStorageHistoryEntry e;
            e.profileId = profileId;
            e.mutedUntilMs = muteUntilMs;
            map.insert(historyKey(profileId, {}), e);
        }
        saveHistoryMap(storePath, map);
    } catch (const std::exception &) {
    }
}

bool isStorageAlertMuted(const QString &storePath,
                         const QString &profileId,
                         StorageAlertSeverity severity,
                         qint64 totalBytes,
                         int cooldownHours,
                         qint64 nowMs) {
    if (storePath.isEmpty() || profileId.isEmpty() || severity == StorageAlertSeverity::Normal)
        return true;
    const auto map = loadStorageUsageHistory(storePath);
    const qint64 cooldownMs = qint64(qMax(1, cooldownHours)) * 3600LL * 1000LL;
    for (auto it = map.cbegin(); it != map.cend(); ++it) {
        if (it.value().profileId != profileId)
            continue;
        if (it.value().mutedUntilMs > nowMs)
            return true;
        if (it.value().lastNotifiedAtMs > 0 && nowMs - it.value().lastNotifiedAtMs < cooldownMs) {
            const bool escalated = int(severity) > int(it.value().lastNotifiedSeverity);
            const bool surged = it.value().lastNotifiedBytes > 0 &&
                                double(totalBytes - it.value().lastNotifiedBytes) >= double(it.value().lastNotifiedBytes) * 0.20;
            if (!escalated && !surged)
                return true;
        }
    }
    return false;
}

void markStorageAlertNotified(const QString &storePath,
                              const QString &profileId,
                              StorageAlertSeverity severity,
                              qint64 totalBytes,
                              qint64 nowMs) {
    if (storePath.isEmpty() || profileId.isEmpty())
        return;
    try {
        auto map = loadStorageUsageHistory(storePath);
        bool touched = false;
        for (auto it = map.begin(); it != map.end(); ++it) {
            if (it.value().profileId == profileId) {
                it.value().lastNotifiedAtMs = nowMs;
                it.value().lastNotifiedSeverity = severity;
                it.value().lastNotifiedBytes = totalBytes;
                touched = true;
            }
        }
        if (!touched) {
            StoredStorageHistoryEntry e;
            e.profileId = profileId;
            e.lastNotifiedAtMs = nowMs;
            e.lastNotifiedSeverity = severity;
            e.lastNotifiedBytes = totalBytes;
            map.insert(historyKey(profileId, {}), e);
        }
        saveHistoryMap(storePath, map);
    } catch (const std::exception &) {
    }
}

StorageAlertEvaluation evaluateStorageAlert(const DatabaseStorageSnapshot &snapshot,
                                            const StorageAlertPolicy &policy) {
    StorageAlertEvaluation eval;
    // Identify top consumer regardless of alert state.
    auto considerTop = [&](const QVector<StorageUsageItem> &items) {
        if (items.isEmpty())
            return;
        const auto &first = items.at(0);
        if (first.totalBytes > eval.topItemBytes) {
            eval.topItemBytes = first.totalBytes;
            eval.topItemName = first.schema.isEmpty() ? first.name : (first.schema + QLatin1Char('.') + first.name);
        }
    };
    considerTop(snapshot.tables);
    considerTop(snapshot.logs);
    if (eval.topItemBytes == 0)
        considerTop(snapshot.databases);

    if (!policy.enabled || !snapshot.error.isEmpty() || snapshot.cancelled)
        return eval;

    auto bump = [&](StorageAlertSeverity s, const QString &reason) {
        if (int(s) > int(eval.severity))
            eval.severity = s;
        eval.reasons.append(reason);
    };

    if (snapshot.maxUsagePercent >= 0.0) {
        if (snapshot.maxUsagePercent >= double(policy.criticalUsagePercent)) {
            bump(StorageAlertSeverity::Critical,
                 quesail::trText(QStringLiteral("%1 使用率达 %2%（严重阈值 %3%）"))
                     .arg(snapshot.maxUsageLabel.isEmpty() ? QStringLiteral("表空间") : snapshot.maxUsageLabel)
                     .arg(QString::number(snapshot.maxUsagePercent, 'f', 1))
                     .arg(policy.criticalUsagePercent));
        } else if (snapshot.maxUsagePercent >= double(policy.warnUsagePercent)) {
            bump(StorageAlertSeverity::Warning,
                 quesail::trText(QStringLiteral("%1 使用率达 %2%（警告阈值 %3%）"))
                     .arg(snapshot.maxUsageLabel.isEmpty() ? QStringLiteral("表空间") : snapshot.maxUsageLabel)
                     .arg(QString::number(snapshot.maxUsagePercent, 'f', 1))
                     .arg(policy.warnUsagePercent));
        }
    }

    if (snapshot.memoryUsagePercent >= 0.0) {
        const QString memLbl = snapshot.memoryLabel.isEmpty() ? QStringLiteral("内存") : snapshot.memoryLabel;
        if (snapshot.memoryUsagePercent >= double(policy.criticalMemoryPercent)) {
            bump(StorageAlertSeverity::Critical,
                 quesail::trText(QStringLiteral("内存使用率达 %1%（%2，严重阈值 %3%）"))
                     .arg(QString::number(snapshot.memoryUsagePercent, 'f', 1), memLbl)
                     .arg(policy.criticalMemoryPercent));
        } else if (snapshot.memoryUsagePercent >= double(policy.warnMemoryPercent)) {
            bump(StorageAlertSeverity::Warning,
                 quesail::trText(QStringLiteral("内存使用率达 %1%（%2，警告阈值 %3%）"))
                     .arg(QString::number(snapshot.memoryUsagePercent, 'f', 1), memLbl)
                     .arg(policy.warnMemoryPercent));
        }
    }

    if (snapshot.totalBytes >= policy.criticalTotalGiB * kGiB) {
        bump(StorageAlertSeverity::Critical,
             quesail::trText(QStringLiteral("总占用 %1 超过严重阈值 %2 GB"))
                 .arg(formatUsageBytes(snapshot.totalBytes))
                 .arg(policy.criticalTotalGiB));
    } else if (snapshot.totalBytes >= policy.warnTotalGiB * kGiB) {
        bump(StorageAlertSeverity::Warning,
             quesail::trText(QStringLiteral("总占用 %1 超过警告阈值 %2 GB"))
                 .arg(formatUsageBytes(snapshot.totalBytes))
                 .arg(policy.warnTotalGiB));
    }

    if (snapshot.previousCapturedAtMs > 0 && snapshot.deltaBytes > 0) {
        const qint64 elapsedMs = snapshot.capturedAtMs - snapshot.previousCapturedAtMs;
        const bool withinWindow = elapsedMs <= 48LL * 3600LL * 1000LL;
        if (withinWindow && snapshot.deltaBytes >= policy.spikeDeltaGiB * kGiB &&
            snapshot.deltaPercent >= double(policy.spikeDeltaPercent)) {
            const StorageAlertSeverity sev = snapshot.deltaBytes >= qMax<qint64>(100, policy.spikeDeltaGiB * 3) * kGiB
                                                 ? StorageAlertSeverity::Critical
                                                 : StorageAlertSeverity::Warning;
            bump(sev,
                 quesail::trText(QStringLiteral("较上次统计激增 +%1 (+%2%)"))
                     .arg(formatUsageBytes(snapshot.deltaBytes))
                     .arg(QString::number(snapshot.deltaPercent, 'f', 1)));
        }
    }

    if (eval.severity == StorageAlertSeverity::Critical) {
        eval.headline = quesail::trText(QStringLiteral("数据库空间与内存严重预警 · %1")).arg(snapshot.profileName);
    } else if (eval.severity == StorageAlertSeverity::Warning) {
        eval.headline = quesail::trText(QStringLiteral("数据库空间与内存预警 · %1")).arg(snapshot.profileName);
    }
    if (!eval.reasons.isEmpty()) {
        QString d = eval.reasons.join(QStringLiteral("；"));
        if (!eval.topItemName.isEmpty() && eval.topItemBytes > 0)
            d += quesail::trText(QStringLiteral("。最大占用：%1（%2）")).arg(eval.topItemName, formatUsageBytes(eval.topItemBytes));
        eval.detail = d;
    }
    return eval;
}

QString formatStorageReportMarkdown(const DatabaseStorageSnapshot &snapshot,
                                    const StorageAlertEvaluation &evaluation) {
    QStringList lines;
    lines.append(quesail::trText(QStringLiteral("# 数据库空间与内存占用明细 · %1")).arg(snapshot.profileName));
    lines.append(quesail::trText(QStringLiteral("- 总占用：%1")).arg(formatUsageBytes(snapshot.totalBytes)));
    if (snapshot.memoryUsedBytes >= 0) {
        QString memLine = quesail::trText(QStringLiteral("- 内存占用：%1")).arg(formatUsageBytes(snapshot.memoryUsedBytes));
        if (snapshot.memoryLimitBytes > 0)
            memLine += QStringLiteral(" / %1").arg(formatUsageBytes(snapshot.memoryLimitBytes));
        if (snapshot.memoryUsagePercent >= 0.0)
            memLine += QStringLiteral(" (%1%)").arg(QString::number(snapshot.memoryUsagePercent, 'f', 1));
        if (!snapshot.memoryLabel.isEmpty())
            memLine += QStringLiteral(" · %1").arg(snapshot.memoryLabel);
        lines.append(memLine);
    }
    if (snapshot.maxUsagePercent >= 0.0)
        lines.append(quesail::trText(QStringLiteral("- 最高水位：%1 (%2%)")).arg(snapshot.maxUsageLabel, QString::number(snapshot.maxUsagePercent, 'f', 1)));
    if (snapshot.previousCapturedAtMs > 0)
        lines.append(quesail::trText(QStringLiteral("- 较上次变化：%1%2")).arg(snapshot.deltaBytes >= 0 ? QStringLiteral("+") : QString{}, formatUsageBytes(snapshot.deltaBytes)));
    if (!evaluation.reasons.isEmpty())
        lines.append(quesail::trText(QStringLiteral("- 预警原因：%1")).arg(evaluation.reasons.join(QStringLiteral("；"))));
    if (!snapshot.tables.isEmpty()) {
        lines.append(QString{});
        lines.append(QStringLiteral("## Top 表与索引"));
        lines.append(QStringLiteral("| 对象 | 数据 | 索引 | 总计 |"));
        lines.append(QStringLiteral("| --- | ---: | ---: | ---: |"));
        for (int i = 0; i < int(snapshot.tables.size()) && i < 20; ++i) {
            const auto &t = snapshot.tables.at(i);
            const QString name = t.schema.isEmpty() ? t.name : (t.schema + QLatin1Char('.') + t.name);
            lines.append(QStringLiteral("| %1 | %2 | %3 | %4 |")
                             .arg(name, formatUsageBytes(t.dataBytes), formatUsageBytes(t.indexBytes), formatUsageBytes(t.totalBytes)));
        }
    }
    if (!snapshot.tablespaces.isEmpty()) {
        lines.append(QString{});
        lines.append(QStringLiteral("## 表空间 / 数据文件"));
        for (int i = 0; i < int(snapshot.tablespaces.size()) && i < 20; ++i) {
            const auto &ts = snapshot.tablespaces.at(i);
            lines.append(QStringLiteral("- %1：%2%3")
                             .arg(ts.name, formatUsageBytes(ts.totalBytes),
                                  ts.usagePercent >= 0.0 ? QStringLiteral(" (%1%)").arg(QString::number(ts.usagePercent, 'f', 1)) : QString{}));
        }
    }
    if (!snapshot.logs.isEmpty()) {
        lines.append(QString{});
        lines.append(QStringLiteral("## 日志 / WAL / Binlog"));
        for (int i = 0; i < int(snapshot.logs.size()); ++i)
            lines.append(QStringLiteral("- %1：%2（%3）").arg(snapshot.logs.at(i).name, formatUsageBytes(snapshot.logs.at(i).totalBytes), snapshot.logs.at(i).detail));
    }
    if (!snapshot.memoryItems.isEmpty()) {
        lines.append(QString{});
        lines.append(QStringLiteral("## 内存占用明细"));
        lines.append(QStringLiteral("| 指标 / 内存池 | 已用 / 配置 | 上限 | 使用率 | 说明 |"));
        lines.append(QStringLiteral("| --- | ---: | ---: | ---: | --- |"));
        for (int i = 0; i < int(snapshot.memoryItems.size()) && i < 30; ++i) {
            const auto &m = snapshot.memoryItems.at(i);
            const QString lim = m.limitBytes > 0 ? formatUsageBytes(m.limitBytes) : QStringLiteral("-");
            const QString pct = m.usagePercent >= 0.0 ? QString::number(m.usagePercent, 'f', 1) + QLatin1Char('%') : QStringLiteral("-");
            lines.append(QStringLiteral("| %1 | %2 | %3 | %4 | %5 |")
                             .arg(m.name, formatUsageBytes(m.totalBytes), lim, pct, m.detail));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace quesail
