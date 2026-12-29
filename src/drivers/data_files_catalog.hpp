// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include <QString>
#include <QVector>
#include <memory>

namespace quesail {

enum class DataFileFormat {
    Parquet,
    Csv,
    Tsv,
    JsonLines,
    Json,
    ArrowIpc,
    DeltaLake,
    Iceberg
};

struct DataFileDataset {
    QString viewName;
    QString path;
    QString relativePath;
    DataFileFormat format = DataFileFormat::Parquet;
    qint64 sizeBytes = 0;
    bool isDirectory = false;
};

struct DataFileScanResult {
    QVector<DataFileDataset> datasets;
    bool truncated = false;
    QString error;
};

QString dataFileFormatName(DataFileFormat format);
QString sanitizeDataFileViewName(const QString &rawName);
QString escapeSqlStringLiteral(const QString &value);
QString buildDataFileReadExpression(const DataFileDataset &dataset);
QString buildDataFileCreateViewSql(const DataFileDataset &dataset);
bool isQueryableObjectStorageFile(const QString &objectKey);
QString buildDuckDbQueryForObjectPath(const QString &uriOrPath, const QString &bucket = {}, const QString &key = {});
DataFileScanResult scanDataFileDatasets(const QString &rootPath, int maxDatasets = 200);
std::unique_ptr<Database> connectDataFiles(const ConnectionProfile &profile);

} // namespace quesail
