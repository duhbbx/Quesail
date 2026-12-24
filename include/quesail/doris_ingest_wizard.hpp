// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QStringList>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. Kafka Routine Load Creation Spec & SQL Builder
// ---------------------------------------------------------------------------

struct DorisRoutineLoadCreateSpec {
    QString dbName;
    QString jobName;
    QString tableName;
    QString kafkaBrokers;
    QString kafkaTopic;
    QString format = QStringLiteral("json");
    QString columnSeparator = QStringLiteral(",");
    QString columns;
    QString whereClause;
    QString jsonPaths;
    bool stripOuterArray = false;
    int desiredConcurrentNumber = 1;
    int maxBatchIntervalSec = 20;
    qint64 maxBatchRows = 200000;
    qint64 maxErrorNumber = 0;
    QString kafkaPartitions;
    QString kafkaOffsets = QStringLiteral("OFFSET_BEGINNING");
    QString securityProtocol;
    QString saslUsername;
    QString saslPassword;
};

QString buildDorisCreateRoutineLoadSql(const DorisRoutineLoadCreateSpec &spec,
                                       bool redactSecrets = true);

// ---------------------------------------------------------------------------
// 2. S3 TVF Import / Outfile Export Spec & SQL Builders
// ---------------------------------------------------------------------------

struct DorisS3TvfSpec {
    QString uri;
    QString format = QStringLiteral("parquet");
    QString endpoint;
    QString region;
    QString accessKey;
    QString secretKey;
    QString columnSeparator = QStringLiteral(",");
    QString targetDb;
    QString targetTable;
    QString columns;
    QString sourceSelectSql;
    bool deleteExistingFiles = false;
    int maxFileSizeMb = 0;
};

QString buildDorisS3TvfInsertSql(const DorisS3TvfSpec &spec,
                                 bool redactSecrets = true);
QString buildDorisS3OutfileSql(const DorisS3TvfSpec &spec,
                               bool redactSecrets = true);

// ---------------------------------------------------------------------------
// 3. Cross-DB -> Doris Migration Planner
// ---------------------------------------------------------------------------

struct DorisMigrationPlanInput {
    DatabaseKind sourceKind = DatabaseKind::MySQL;
    QString sourceDdl;
    QString targetDb;
    QString targetTable;
    QString keyModel = QStringLiteral("DUPLICATE");
    QStringList keyColumns;
    QString bucketColumn;
    int buckets = 8;
    int replicationNum = 1;
    QString feHost = QStringLiteral("127.0.0.1");
    int feHttpPort = 8030;
    QString user = QStringLiteral("root");
    QString sampleFilePath;
};

struct DorisMigrationPlanResult {
    QString dorisDdl;
    QString streamLoadCurl;
    QStringList notes;
    QStringList warnings;
    bool valid = false;
};

DorisMigrationPlanResult buildDorisMigrationPlan(const DorisMigrationPlanInput &input);

} // namespace quesail
