// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/query_service.hpp"
#include "quesail/table_design.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

struct DeferredResultSourceTask {
    struct Item {
        int resultIndex = 0;
        QString sql;
        QueryResult snapshot;
    };
    QString sessionKey;
    ConnectionProfile sourceProfile;
    QString schema;
    QString sessionId;
    quint64 executionId = 0;
    bool allowExplicitColumns = false;
    int totalResults = 0;
    QVector<Item> items;
    QVector<std::optional<QueryDataSource>> preResolved;
};

/**
 * @brief Short-TTL per-session cache for resolved QueryDataSource metadata.
 *
 * Cleared immediately on DDL, USE, SET, ROLLBACK, or session reconnect so stale
 * column comments, primary keys, or edit identities are never served.
 */
class QuerySourceCache {
public:
    static constexpr int kMaxEntries = 64;
    static constexpr qint64 kTtlMs = 30000;

    void clear() {
        entries_.clear();
        order_.clear();
    }

    std::optional<QueryDataSource> lookup(const QString &database,
                                          const QString &schema,
                                          const QString &sql,
                                          bool allowExplicitColumns,
                                          const QueryResult &snapshot,
                                          DatabaseKind driver) const {
        if (driver == DatabaseKind::Dolt || driver == DatabaseKind::Doltgres ||
            driver == DatabaseKind::Hive || driver == DatabaseKind::Impala ||
            usesSparkObjectDialect(driver)) {
            return std::nullopt;
        }
        const QString key = makeKey(database, schema, sql, allowExplicitColumns);
        const auto it = entries_.constFind(key);
        if (it == entries_.cend() || it->timer.elapsed() >= kTtlMs)
            return std::nullopt;
        if (!snapshotCompatible(it->source, snapshot, driver))
            return std::nullopt;
        return it->source;
    }

    void store(const QString &database,
               const QString &schema,
               const QString &sql,
               bool allowExplicitColumns,
               const QueryDataSource &source) {
        const QString key = makeKey(database, schema, sql, allowExplicitColumns);
        if (!entries_.contains(key)) {
            while (int(entries_.size()) >= kMaxEntries && !order_.isEmpty()) {
                const QString oldest = order_.takeFirst();
                entries_.remove(oldest);
            }
            order_.push_back(key);
        }
        Entry entry;
        entry.source = source;
        entry.timer.start();
        entries_.insert(key, std::move(entry));
    }

private:
    struct Entry {
        QueryDataSource source;
        QElapsedTimer timer;
    };

    static QString makeKey(const QString &database,
                           const QString &schema,
                           const QString &sql,
                           bool allowExplicitColumns) {
        return database + QChar(0x1f) + schema + QChar(0x1f) + sql.trimmed() +
               QChar(0x1f) + (allowExplicitColumns ? QLatin1Char('1') : QLatin1Char('0'));
    }

    static bool requiresUntruncatedSnapshot(DatabaseKind driver) {
        if (driver == DatabaseKind::SQLite || driver == DatabaseKind::SQLServer ||
            isMySqlFamily(driver) || usesPostgresResultValues(driver)) {
            return false;
        }
        return true;
    }

    static bool snapshotCompatible(const QueryDataSource &source,
                                   const QueryResult &snapshot,
                                   DatabaseKind driver) {
        if (!source.editableSnapshot)
            return true;
        if (!source.editableSnapshot->versions.isEmpty())
            return false;
        if (snapshot.cellTruncated || !snapshot.error.isEmpty() || snapshot.cancelled)
            return false;
        if (requiresUntruncatedSnapshot(driver) && snapshot.truncated)
            return false;
        const auto &table = source.editableSnapshot->table;
        if (int(snapshot.columns.size()) != int(table.columns.size()))
            return false;
        for (int i = 0; i < int(table.columns.size()); ++i) {
            if (snapshot.columns.at(i) != table.columns.at(i).name)
                return false;
        }
        if (usesTypedPgwireValues(driver)) {
            const auto identity = table.node.tableProperties.value(QStringLiteral("queryEditIdentity")).toString();
            const quint32 oid = identity.section(QLatin1Char('/'), 2, 2).toUInt();
            if (oid == 0 || int(snapshot.columnTableOids.size()) != int(snapshot.columns.size()))
                return false;
            for (quint32 srcOid : snapshot.columnTableOids) {
                if (srcOid != oid)
                    return false;
            }
        }
        const auto keys = primaryKeyColumns(table);
        if (keys.isEmpty())
            return false;
        for (const auto &row : snapshot.rows) {
            if (int(row.size()) != int(table.columns.size()))
                return false;
            for (int keyIdx : keys) {
                if ((!row.at(keyIdx).isValid() || row.at(keyIdx).isNull()) &&
                    (driver != DatabaseKind::Phoenix || !table.columns.at(keyIdx).nullable)) {
                    return false;
                }
            }
        }
        return true;
    }

    QHash<QString, Entry> entries_;
    QStringList order_;
};

inline QueryResultSourcesUpdate resolveDeferredResultSources(Database &db,
                                                             QuerySourceCache &cache,
                                                             const DeferredResultSourceTask &task,
                                                             const Cancellation &cancel) {
    QueryResultSourcesUpdate update;
    update.sessionId = task.sessionId;
    update.executionId = task.executionId;
    update.resultDataSources = task.preResolved;
    update.resultDataSources.resize(task.totalResults);
    for (const auto &item : task.items) {
        if ((cancel && cancel->load()) || !db.healthy())
            break;
        try {
            auto source = queryDataSource(db, task.sourceProfile, item.sql, cancel,
                                          &item.snapshot, task.allowExplicitColumns);
            if (source) {
                source->sourceSql = item.sql;
                cache.store(task.sourceProfile.database, task.schema, item.sql,
                            task.allowExplicitColumns, *source);
            }
            if (item.resultIndex >= 0 && item.resultIndex < int(update.resultDataSources.size()))
                update.resultDataSources[item.resultIndex] = std::move(source);
        } catch (const std::exception &) {
            // Keep result readable even if background source resolution fails.
        }
    }
    for (const auto &entry : update.resultDataSources) {
        if (entry) {
            update.dataSource = entry;
            break;
        }
    }
    return update;
}

} // namespace quesail
