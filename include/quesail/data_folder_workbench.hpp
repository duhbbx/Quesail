// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QDateTime>
#include <QMap>
#include <QString>
#include <QVector>

namespace quesail {

/**
 * Supported dataset formats discovered inside a local data folder.
 */
enum class DataFolderFileKind {
    Parquet,
    Csv,
    Tsv,
    JsonLines,
    Json,
    ArrowIpc,
    DeltaLake,
    Iceberg
};

/**
 * Metadata for a single data file or lakehouse table directory.
 */
struct DataFolderFileEntry {
    QString relativePath;
    QString fullPath;
    QString viewName;
    DataFolderFileKind format = DataFolderFileKind::Parquet;
    qint64 sizeBytes = 0;
    QDateTime modifiedAt;
    bool isDirectory = false;
};

/**
 * Aggregated result from scanning a local data folder.
 */
struct DataFolderScanSummary {
    QString rootPath;
    QVector<DataFolderFileEntry> entries;
    QMap<QString, int> formatCounts;
    qint64 totalBytes = 0;
    bool truncated = false;
    QString error;
};

/**
 * Returns the display label for a data folder format kind.
 */
QString dataFolderFormatLabel(DataFolderFileKind kind);

/**
 * Normalizes an arbitrary file or directory name into a safe SQL view identifier.
 */
QString sanitizeDataFolderViewName(const QString &rawName);

/**
 * Escapes a filesystem path as a DuckDB single-quoted SQL string literal.
 */
QString escapeDuckDbPathLiteral(const QString &path);

/**
 * Recursively scans a local file or directory for analytics datasets.
 * Skips hidden and junk directories such as `.git` and `node_modules`.
 */
DataFolderScanSummary scanDataFolder(const QString &rootPath, int maxFiles = 500);

/**
 * Builds the DuckDB table-function expression for reading a scanned entry.
 */
QString buildDataFolderReadExpr(const DataFolderFileEntry &entry);

/**
 * Builds a bounded SELECT preview query for a scanned entry.
 */
QString buildDataFolderPreviewSql(const DataFolderFileEntry &entry, int limit = 100);

/**
 * Builds a DESCRIBE query to inspect column names and types of an entry.
 */
QString buildDataFolderSchemaSql(const DataFolderFileEntry &entry);

/**
 * Builds a row-count aggregation query for an entry.
 */
QString buildDataFolderCountSql(const DataFolderFileEntry &entry);

/**
 * Builds a multi-file DuckDB JOIN query across the supplied entries with aliases t1, t2, ...
 */
QString buildDataFolderJoinSql(const QVector<DataFolderFileEntry> &entries,
                               const QString &joinType = QStringLiteral("INNER JOIN"),
                               const QString &joinKey = QStringLiteral("id"));

/**
 * Builds a DuckDB COPY (...) TO '...' (FORMAT PARQUET, COMPRESSION ...) export statement.
 */
QString buildDataFolderExportParquetSql(const QString &querySql,
                                        const QString &outputPath,
                                        const QString &compression = QStringLiteral("ZSTD"));

/**
 * Executes a SQL statement against the DataFiles/DuckDB connector for the given profile.
 */
QueryResult executeDataFolderSql(const ConnectionProfile &profile,
                                 const QString &sql,
                                 QueryLimits limits = {},
                                 const Cancellation &cancel = {});

} // namespace quesail
