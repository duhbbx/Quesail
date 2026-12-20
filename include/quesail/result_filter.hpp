// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "types.hpp"
#include <QJsonObject>
#include <optional>

namespace quesail {
bool supportsCachedSqlWhere(DatabaseKind);
QVector<int> filterCachedDocuments(const QueryResult&, const QString& filter, const Cancellation&, int column = 0);
QVector<int> filterCachedResult(const QueryResult&, DatabaseKind, const QString& where, const Cancellation&);
QVector<int> filterCachedResultQuickSearch(const QueryResult& result,
                                           const QString& query,
                                           bool caseSensitive = false);

struct QueryPaginationCursor {
    QString queryFingerprint;
    qint64 offset = 0;
    int pageSize = 1000;
    QString sortKey;
    QString lastKeyValue;
};
QString encodeQueryPaginationCursor(const QueryPaginationCursor& cursor);
std::optional<QueryPaginationCursor> decodeQueryPaginationCursor(const QString& token);
QueryLimits computeAdaptiveFetchLimits(const QStringList& columnTypes, const QueryLimits& baseLimits = {});
QueryLimits computeLobAwareFetchLimits(const QStringList& columnTypes,
                                       qint64 estimatedAvgCellBytes,
                                       const QueryLimits& baseLimits = {});

QString formatBinaryCellHexPreview(const QByteArray& bytes,
                                   int maxPreviewBytes = 64,
                                   bool postgresSlashXPrefix = true);
QString formatArrayCellPreview(const QStringList& elements,
                               int fullPreviewLimit = 10,
                               int maxChars = 256);
enum class RedisKeyFilterMode { Contains = 0, StartsWith, EndsWith, Exact, Glob };
QString buildRedisKeyFilterPattern(const QString& rawQuery,
                                   RedisKeyFilterMode mode = RedisKeyFilterMode::Contains);
QString buildPostgresIlikeFilterPattern(const QString& rawInput);
struct NamedFilterPreset {
    QString name;
    QString tableKey;
    QString whereClause;
    QString orderByClause;
};
QJsonObject serializeNamedFilterPreset(const NamedFilterPreset& preset);
NamedFilterPreset parseNamedFilterPreset(const QJsonObject& obj);
QString appendParenthesizedResultSetFilter(const QString& existingWhereClause,
                                           const QString& additionalFilter);
QString buildDateBetweenFilterSql(DatabaseKind kind,
                                  const QString& columnName,
                                  const QString& startDateIso,
                                  const QString& endDateIso,
                                  bool inclusiveEndOfDay = true);
QString buildCleanFullTextSearchWhereClause(const QString& fullTextPredicate,
                                            const QString& staleTableFilter,
                                            bool inheritTableFilters = false);
QStringList trimRecentFiltersHistory(const QStringList& filters,
                                     int maxEntries = 50,
                                     int maxTotalBytes = 16384);
QString buildQuotedFetchLimitedSelectSql(DatabaseKind kind,
                                         const QString& schemaName,
                                         const QString& tableName,
                                         int fetchSize);
QString formatResultFilterValueLiteral(const QString& rawInput, const QString& columnTypeName);
}
