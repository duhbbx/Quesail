// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/duckdb_ops.hpp"
#include "quesail/local_file_analytics.hpp"
#include "quesail/types.hpp"

#include <QPair>
#include <QString>
#include <QVector>

namespace quesail {

struct TableColumn;

enum class DuckDbLakehouseFormat {
    Iceberg,
    Delta,
};

// Pure SQL builders & drop-file helpers (unit-testable without a live DuckDB engine).
QString buildDuckDbSummarizeSql(const QString &schema, const QString &tableOrQuery,
                                bool isRawQuery = false);
QString buildDuckDbStorageInfoSql(const QString &schema, const QString &table);
QString buildDuckDbDeltaQuerySql(const QString &deltaPathOrUri, int limit = 1000);
QString buildDuckDbIcebergTimeTravelSql(const QString &icebergPathOrUri, qint64 snapshotId,
                                        int limit = 1000);
QString buildDuckDbSpatialPreviewSql(const QString &schema, const QString &table,
                                     const QVector<QPair<QString, QString>> &columnsAndTypes,
                                     int limit = 100);
bool isSupportedDuckDbDropFile(const QString &filePath);
QString suggestDuckDbObjectNameFromFile(const QString &filePath);
QString buildDuckDbExternalViewSql(const QString &schema, const QString &viewName,
                                   const QString &filePath, bool replace = true);
int applyDuckDbGeometryColumnProjections(QStringList &select, QVector<TableColumn> &columns);

// Database-executing analytics operations (run off GUI thread).
DuckDbOpResult summarizeDuckDbTarget(const ConnectionProfile &profile, const QString &schema,
                                     const QString &tableOrQuery, bool isRawQuery,
                                     const Cancellation &cancel);
DuckDbOpResult inspectDuckDbTableStorage(const ConnectionProfile &profile, const QString &schema,
                                         const QString &table, const Cancellation &cancel);
DuckDbOpResult queryDuckDbLakehouse(const ConnectionProfile &profile,
                                    DuckDbLakehouseFormat format, const QString &pathOrUri,
                                    DuckDbIcebergQueryKind icebergKind, qint64 snapshotId,
                                    int limit, const Cancellation &cancel);
DuckDbOpResult previewDuckDbSpatialTable(const ConnectionProfile &profile, const QString &schema,
                                         const QString &table, int limit,
                                         const Cancellation &cancel);
DuckDbOpResult createDuckDbExternalViewFromFile(const ConnectionProfile &profile,
                                                const QString &schema, const QString &viewName,
                                                const QString &filePath, bool replace,
                                                const Cancellation &cancel);

} // namespace quesail
