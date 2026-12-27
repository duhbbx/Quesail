// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace quesail {

// ---------------------------------------------------------------------------
// Vector DB helpers (Qdrant / Milvus / Weaviate / ChromaDB)
// ---------------------------------------------------------------------------

enum class VectorMetric {
    Cosine,
    Dot,
    L2
};

struct VectorSearchRequest {
    QString collection;
    QVector<double> queryVector;
    QString queryText;
    int topK = 10;
    VectorMetric metric = VectorMetric::Cosine;
    QString payloadFilterJson;
    QString databaseName;
    QString vectorField;
};

struct VectorSearchHit {
    QString id;
    double score = 0.0;
    QString payloadJson;
    int vectorDims = 0;
};

struct VectorBatchValidation {
    bool valid = false;
    int itemCount = 0;
    int vectorDims = 0;
    bool consistentDims = true;
    QString error;
};

bool isVectorDatabaseKind(DatabaseKind kind);
QString vectorMetricKey(VectorMetric metric);
QVector<double> parseVectorVectorText(const QString &csvOrJson, QString *error = nullptr);
QString buildVectorSearchCommand(DatabaseKind kind, const VectorSearchRequest &req);
QVector<VectorSearchHit> parseVectorSearchHits(DatabaseKind kind,
                                               const QByteArray &json,
                                               QString *error = nullptr);
VectorBatchValidation validateVectorPointsJson(const QString &pointsJson);
QString buildVectorBatchUpsertCommand(DatabaseKind kind,
                                      const QString &collection,
                                      const QString &pointsJson,
                                      QString *error = nullptr);
QString buildVectorCollectionIndexSummary(DatabaseKind kind,
                                          const QString &collection,
                                          VectorMetric metric,
                                          int dims,
                                          int hnswM = 16,
                                          int hnswEfConstruct = 100);

// ---------------------------------------------------------------------------
// DynamoDB helpers
// ---------------------------------------------------------------------------

struct DynamoQuerySpec {
    QString table;
    QString indexName;
    QString partitionKey;
    QString partitionValue;
    QString sortKey;
    QString sortOp;
    QString sortValue;
    QString sortValueEnd;
    int limit = 50;
    bool scanForward = true;
};

QString buildDynamoQueryJson(const DynamoQuerySpec &spec);
QString buildDynamoPartiQl(const DynamoQuerySpec &spec);

// ---------------------------------------------------------------------------
// HBase helpers
// ---------------------------------------------------------------------------

struct HBaseScanSpec {
    QString table;
    QString startRow;
    QString stopRow;
    QString rowPrefix;
    QString columnFamily;
    int maxVersions = 3;
    int limit = 100;
};

struct HBaseScannedCellVersion {
    QString rowKey;
    QString columnFamily;
    QString qualifier;
    qint64 timestamp = 0;
    QString value;
};

QString buildHBaseScanCommand(const HBaseScanSpec &spec);
QVector<HBaseScannedCellVersion> parseHBaseVersionsJson(const QByteArray &json,
                                                 QString *error = nullptr);

// ---------------------------------------------------------------------------
// Meilisearch helpers
// ---------------------------------------------------------------------------

QString buildMeilisearchSettingsJson(const QStringList &rankingRules,
                                     const QString &synonymsJson,
                                     const QStringList &filterableAttrs,
                                     const QStringList &searchableAttrs,
                                     const QStringList &sortableAttrs = QStringList(),
                                     QString *error = nullptr);

// ---------------------------------------------------------------------------
// Time-Series helpers
// ---------------------------------------------------------------------------

struct TsSeriesPoint {
    qint64 epochMs = 0;
    double value = 0.0;
};

struct TsSeries {
    QString name;
    QString tags;
    QVector<TsSeriesPoint> points;
};

struct TsSeriesStats {
    bool valid = false;
    int count = 0;
    double minValue = 0.0;
    double maxValue = 0.0;
    double avgValue = 0.0;
    double lastValue = 0.0;
};

QVector<TsSeries> parseTimeSeriesMultiResult(const QVector<QString> &cols,
                                             const QVector<QVector<QString>> &rows);
TsSeriesStats computeSeriesStats(const TsSeries &series);
QString buildRetentionPolicySql(DatabaseKind kind, const QString &target, int days);

} // namespace quesail
