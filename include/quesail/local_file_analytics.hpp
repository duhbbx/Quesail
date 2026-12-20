// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class LocalFileFormat { Auto, Parquet, Csv, Tsv, Json, Ndjson, Xlsx };

struct LocalFileSource {
    QString alias;
    QString path;
    LocalFileFormat format = LocalFileFormat::Auto;
    qint64 fileSizeBytes = 0;
    QStringList columns;
    QStringList columnTypes;
    QueryResult preview;
};

struct LocalFileQueryResult {
    QueryResult result;
    QString engineUsed; // "DuckDB" or "SQLite"
    QString error;
    bool cancelled = false;
};

LocalFileFormat detectLocalFileFormat(const QString &path);
LocalFileFormat detectLocalFileFormatFromHeader(const QByteArray &headerBytes,
                                                const QString &fallbackPath = {});
DatabaseKind detectLocalDatabaseFileKind(const QString &path);
QString localFileFormatLabel(LocalFileFormat format);
QString sanitizeFileAlias(const QString &fileName);
QString duckDbReadExpression(const LocalFileSource &source);
enum class ParquetCompression { Zstd, Snappy, Gzip, Uncompressed };
QString buildDuckDbCopyToParquetSql(const QString &selectSql,
                                    const QString &outputPath,
                                    ParquetCompression compression = ParquetCompression::Zstd);
struct DetectedTextEncoding {
    QString codecName;
    bool hasBom = false;
    int bomLength = 0;
};
DetectedTextEncoding detectTextEncoding(const QByteArray &sampleBytes);
QString buildDuckDbSearchPathSql(const QString &directoryPath);
bool isMotherDuckConnectionTarget(const QString &hostOrPath);
QString buildMotherDuckTablesCatalogSql(const QString &database, const QString &schema = {});
LocalFileSource inspectLocalFile(const QString &path, int previewRows = 100,
                                 const Cancellation &cancel = cancellation());
LocalFileQueryResult queryLocalFiles(const QVector<LocalFileSource> &sources,
                                     const QString &sql,
                                     QueryLimits limits = {},
                                     const Cancellation &cancel = cancellation());

enum class DuckDbIcebergQueryKind { ScanData, Snapshots, Metadata };
QStringList buildDuckDbIcebergSetupSql(bool allowUnsignedExtensions = false);
QString buildDuckDbIcebergQuerySql(const QString &icebergPathOrUri,
                                   DuckDbIcebergQueryKind queryKind = DuckDbIcebergQueryKind::ScanData,
                                   int limit = 1000,
                                   QString *error = nullptr);

struct JsonBulkImportPreview {
    bool valid = false;
    bool isNdjson = false;
    QStringList columns;
    QStringList inferredTypes;
    QVector<QVector<QVariant>> rows;
    bool truncated = false;
    QString error;
};
JsonBulkImportPreview parseJsonBulkImportPreview(const QByteArray &jsonBytes,
                                                 int maxRows = 1000,
                                                 int maxColumns = 256);

struct DbfFieldDescriptor {
    QString name;
    QChar typeCode;
    int length = 0;
    int decimalCount = 0;
};

struct DbfTablePreview {
    bool valid = false;
    int version = 0;
    int declaredRecordCount = 0;
    int headerBytes = 0;
    int recordBytes = 0;
    bool truncated = false;
    QVector<DbfFieldDescriptor> fields;
    QVector<QStringList> rows;
    QString error;
};

DbfTablePreview parseDbfPreview(const QByteArray &dbfBytes,
                                int maxRows = 1000,
                                int maxFields = 256);

QString generateCreateTableDdlFromPreview(DatabaseKind kind,
                                          const QString &schema,
                                          const QString &tableName,
                                          const QStringList &columnNames,
                                          const QStringList &inferredTypes);

QStringList wrapImportStatementsInTransaction(DatabaseKind kind,
                                              const QStringList &statements,
                                              bool useTransaction = true);

struct FlatFileUpdatePlan {
    int generatedStatements = 0;
    int skippedRowsMissingKey = 0;
    bool truncated = false;
    QStringList statements;
    QString error;
};

FlatFileUpdatePlan buildUpdateFromFlatFileSql(DatabaseKind kind,
                                              const QString &schema,
                                              const QString &tableName,
                                              const QStringList &headers,
                                              const QVector<QStringList> &rows,
                                              const QStringList &keyColumns,
                                              bool skipEmptyValues = false,
                                              int maxRows = 5000);

QStringList buildBatchedMultiRowInsertSql(DatabaseKind kind,
                                          const QString &schema,
                                          const QString &tableName,
                                          const QStringList &columns,
                                          const QVector<QStringList> &rows,
                                          int rowsPerInsert = 500);

QStringList sanitizeCsvRecordTrailingLineEndings(const QStringList &fields);

struct ImportColumnMappingEntry {
    QString targetColumn;
    int sourceColumnIndex = -1;
    QString defaultFallbackValue;
};

QVector<QStringList> projectImportRowsWithDefaults(const QVector<QStringList> &sourceRows,
                                                   const QVector<ImportColumnMappingEntry> &mappings,
                                                   int maxRows = 50000);

struct CsvImportRowIntegrityReport {
    qint64 parsedRows = 0;
    qint64 skippedBlankRows = 0;
    qint64 malformedQuoteRows = 0;
    bool consistent = true;
};

CsvImportRowIntegrityReport auditCsvRecordStreamIntegrity(const QString &csvContent,
                                                          QChar delimiter = QLatin1Char(','));

} // namespace quesail

Q_DECLARE_METATYPE(quesail::LocalFileFormat)
Q_DECLARE_METATYPE(quesail::LocalFileSource)
Q_DECLARE_METATYPE(quesail::LocalFileQueryResult)
