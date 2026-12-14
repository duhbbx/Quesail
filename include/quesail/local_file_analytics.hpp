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

} // namespace quesail

Q_DECLARE_METATYPE(quesail::LocalFileFormat)
Q_DECLARE_METATYPE(quesail::LocalFileSource)
Q_DECLARE_METATYPE(quesail::LocalFileQueryResult)
