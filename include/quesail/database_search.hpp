// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "catalog.hpp"
#include <QFlags>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

namespace quesail {

struct ConnectionProfile;

enum class DatabaseSearchScope { Data = 1, ObjectNames = 2, ObjectDefinitions = 4, Comments = 8, All = 15 };
Q_DECLARE_FLAGS(DatabaseSearchScopes, DatabaseSearchScope)
Q_DECLARE_OPERATORS_FOR_FLAGS(DatabaseSearchScopes)
enum class DatabaseSearchMode { Contains, StartsWith, Exact, WholeWord, Regex };

struct DatabaseSearchRequest {
    QString schema, text;
    DatabaseSearchScopes scope = DatabaseSearchScope::All;
    DatabaseSearchMode mode = DatabaseSearchMode::Contains;
    QStringList objectKinds;
    bool inferDocumentFields = true;
    bool excludeSystemObjects = true;
    bool separateFields = false;
    bool refreshVectorCatalog = false;
    bool caseSensitive = false;
};

using SearchHighlightRanges = QVector<QPair<int, int>>;

struct DatabaseSearchSnippet {
    QString text;
    SearchHighlightRanges highlights;
};

struct DatabaseSearchHit {
    CatalogNode node;
    qint64 matches = 0;
    QString previewSql;
    QString definition;
    QString matchedIn, excerpt;
    QString objectFingerprint{};
    SearchHighlightRanges nameHighlights{};
    DatabaseSearchSnippet matchPreview{};
};

using DatabaseSearchHitSink = std::function<void(const DatabaseSearchHit&)>;

struct DatabaseSearchResult {
    QVector<DatabaseSearchHit> hits;
    QStringList warnings;
    int scanned = 0, skipped = 0, cachedScopes = 0, refreshedScopes = 0;
};

using DatabaseProgress = std::function<void(int, int)>;

QString databaseSearchRegexError(const QString& pattern, bool caseSensitive = false);
bool databaseSearchKindHasCode(const QString& kind);
DatabaseSearchResult searchDatabase(const ConnectionProfile&, const DatabaseSearchRequest&,
                                    const Cancellation&, const DatabaseProgress& = {});
DatabaseSearchResult searchDatabaseObjects(const ConnectionProfile&, const QString& database,
                                           const DatabaseSearchRequest&, const QString& cachePath,
                                           bool canRefresh, const Cancellation&, const DatabaseSearchHitSink& = {});

} // namespace quesail
