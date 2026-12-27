// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. Distributed Explain Plan Normalizer
// ---------------------------------------------------------------------------

struct DistPlanNode {
    QString id;
    QString operatorName;
    QString detail;
    qint64 estimatedRows = -1;
    qint64 estimatedBytes = -1;
    QString distribution;
    QVector<DistPlanNode> children;
};

QVector<DistPlanNode> parseDistributedExplainPlan(DatabaseKind kind,
                                                  const QString &rawTextOrJson);

// ---------------------------------------------------------------------------
// 2. Lakehouse & Cloud DW DDL Decompiler / Formatter
// ---------------------------------------------------------------------------

struct LakehouseColumnMeta {
    QString name;
    QString dataType;
    bool nullable = true;
    QString comment;
};

struct LakehouseTableMeta {
    QString catalog;
    QString schema;
    QString table;
    QVector<LakehouseColumnMeta> columns;
    QStringList partitionKeys;
    QStringList bucketKeys;
    int buckets = 0;
    QString format;
    QString location;
    QVector<QPair<QString, QString>> properties;
};

QString decompileLakehouseTableDdl(DatabaseKind kind, const LakehouseTableMeta &meta);

// ---------------------------------------------------------------------------
// 3. OLAP Partition / Tablet Skew & Compaction Health Analyzer
// ---------------------------------------------------------------------------

enum class OlapHealthLevel {
    Ok,
    Warn,
    Critical
};

struct OlapPartitionHealth {
    QString table;
    QString partition;
    qint64 rows = 0;
    qint64 bytes = 0;
    int partsOrTablets = 0;
    double compactionScore = 0.0;
    double skewRatio = 0.0;
    OlapHealthLevel warningLevel = OlapHealthLevel::Ok;
    QString recommendation;
};

QVector<OlapPartitionHealth> analyzeOlapPartitionSkew(const QVector<OlapPartitionHealth> &raw);
QString olapHealthLevelLabel(OlapHealthLevel level);
QString formatOlapBytes(qint64 bytes);

// ---------------------------------------------------------------------------
// 4. OLAP Load / Merge / Mutation Job Parser
// ---------------------------------------------------------------------------

struct OlapLoadJobEntry {
    QString jobId;
    QString label;
    QString table;
    QString state;
    double progress = 0.0;
    qint64 loadedRows = 0;
    QString errorMsg;
    QString createdAt;
};

QVector<OlapLoadJobEntry> parseOlapLoadJobs(DatabaseKind kind,
                                            const QVector<QString> &cols,
                                            const QVector<QVector<QString>> &rows);
QString normalizeOlapJobState(const QString &rawState);

// ---------------------------------------------------------------------------
// 5. Diagnostic SQL Builders
// ---------------------------------------------------------------------------

QString buildClickHousePartsHealthSql();
QString buildClickHouseMutationsSql();
QString buildDorisPartitionsHealthSql(const QString &db);
QString buildDorisLoadJobsSql(const QString &db);
QString buildLakehousePartitionsSql(DatabaseKind kind,
                                    const QString &schema,
                                    const QString &table);

} // namespace quesail
