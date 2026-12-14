#pragma once
#include "types.hpp"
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
}
