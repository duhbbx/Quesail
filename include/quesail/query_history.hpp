// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QMetaType>
#include <QString>
#include <QVector>
#include <optional>

namespace quesail {

enum class QueryHistoryStatus { Succeeded, Failed, Cancelled };

struct QueryHistoryEntry {
    qint64 id = 0;
    qint64 executedAtUtcMs = 0;
    QString profileId;
    QString connectionName;
    ConnectionEnvironment environment = ConnectionEnvironment::Unspecified;
    DatabaseKind driver = DatabaseKind::Unknown;
    QString database;
    QString schema;
    QString sql;
    qint64 durationMs = 0;
    qint64 affectedRows = 0;
    qint64 returnedRows = 0;
    QueryHistoryStatus status = QueryHistoryStatus::Succeeded;
    QString errorSummary;
    bool truncated = false;
};

struct QueryHistoryFilter {
    QString searchText;
    QString profileId;
    bool filterByProfileIds = false;
    QStringList profileIds;
    std::optional<QueryHistoryStatus> status;
    qint64 sinceUtcMs = 0;
    int limit = 500;
    int offset = 0;
};

// Redacts credential literals and caps SQL to 64 KiB at a valid UTF-8 boundary.
QString sanitizeHistorySql(const QString &sql, bool *truncated = nullptr);

// Returns the SQLite file path (<dataDirectory>/query-history.sqlite).
QString queryHistoryPath(const QString &dataDirectory);

// Short-lived SQLite-backed local store for executed SQL audit history.
class QueryHistoryStore {
public:
    explicit QueryHistoryStore(const QString &dbPath);

    qint64 record(QueryHistoryEntry entry, int maxEntries = 5000, int maxDays = 90);
    QVector<QueryHistoryEntry> query(const QueryHistoryFilter &filter = {}) const;
    bool remove(qint64 id);
    int clearProfile(const QString &profileId);
    bool clearAll();
    int count() const;

private:
    QString dbPath_;
};

QString exportQueryHistorySql(const QVector<QueryHistoryEntry> &entries);
QByteArray exportQueryHistoryJson(const QVector<QueryHistoryEntry> &entries);
QVector<QueryHistoryEntry> deduplicateRecentHistoryEntries(const QVector<QueryHistoryEntry> &entries,
                                                           int maxResults = 100);

struct QueryHistoryRetentionPolicy {
    int maxEntries = 2000;
    int maxAgeDays = 90;
    bool saveFailedQueries = true;
    bool deduplicateConsecutive = true;
};
QueryHistoryRetentionPolicy normalizeQueryHistoryRetentionPolicy(const QueryHistoryRetentionPolicy &raw);
QVector<QueryHistoryEntry> sortQueryHistoryByDuration(QVector<QueryHistoryEntry> entries,
                                                      bool descending = true);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::QueryHistoryStatus)
Q_DECLARE_METATYPE(quesail::QueryHistoryEntry)
Q_DECLARE_METATYPE(QVector<quesail::QueryHistoryEntry>)
