// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "catalog.hpp"
#include "database_search.hpp"
#include "table_design.hpp"

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <functional>

namespace quesail {

struct ConnectionProfile;

enum class FullTextColumnScope {
    TextOnly,
    TextAndNumeric,
    AllScalar
};

struct FullTextDataSearchOptions {
    QString database;
    QString schema;
    QStringList tables;
    QVector<CatalogNode> targetNodes;
    QString query;
    DatabaseSearchMode mode = DatabaseSearchMode::Contains;
    bool caseSensitive = false;
    FullTextColumnScope columnScope = FullTextColumnScope::TextAndNumeric;
    int maxMatchesPerTable = 20;
    int maxTotalMatches = 500;
    int maxColumnsPerTable = 40;
};

struct FullTextDataMatch {
    CatalogNode table;
    QString matchedColumn;
    QString matchedValue;
    QString rowSummary;
    QString previewSql;
    QVariant filterValue;
};

struct FullTextDataSearchResult {
    QVector<FullTextDataMatch> matches;
    int tablesScanned = 0;
    int tablesMatched = 0;
    bool truncated = false;
    bool cancelled = false;
    QStringList warnings;
};

QStringList filterSearchableColumns(const QVector<TableColumn> &columns,
                                    FullTextColumnScope scope,
                                    int maxColumns = 40);

QString buildFullTextTableScanSql(DatabaseKind dialect,
                                  const CatalogNode &table,
                                  const QStringList &columns,
                                  const FullTextDataSearchOptions &options,
                                  QVector<QVariant> &bindParams);

FullTextDataSearchResult runFullTextDataSearch(
    const ConnectionProfile &profile,
    const FullTextDataSearchOptions &options,
    const Cancellation &cancel,
    const std::function<void(int done, int total, const QString &tableName)> &onProgress = {},
    const std::function<void(const FullTextDataMatch &)> &onMatch = {});

} // namespace quesail
