// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. Dynamic Partition
// ---------------------------------------------------------------------------

struct DorisDynamicPartitionConfig {
    bool enable = true;
    QString timeUnit = QStringLiteral("DAY");
    int start = -7;
    int end = 3;
    QString prefix = QStringLiteral("p");
    int buckets = 8;
    int replicationNum = 1;
    bool createHistoryPartition = false;
    int historyPartitionNum = 0;
};

struct DorisDynamicPartitionTableInfo {
    QString tableName;
    bool enable = false;
    QString timeUnit;
    QString start;
    QString end;
    QString prefix;
    QString buckets;
    QString replicationNum;
    QString startOf;
    QString lastUpdateTime;
    QString lastSchedulerTime;
    QString state;
    QString lastCreatePartitionMsg;
    QString lastDropPartitionMsg;
};

QString buildDorisShowDynamicPartitionTablesSql(const QString &dbName = {});
QVector<DorisDynamicPartitionTableInfo> parseDorisDynamicPartitionTables(const QueryResult &result);
QString buildDorisAlterDynamicPartitionSql(const QString &dbName,
                                           const QString &tableName,
                                           const DorisDynamicPartitionConfig &cfg);

// ---------------------------------------------------------------------------
// 2. Partitions
// ---------------------------------------------------------------------------

struct DorisPartitionInfo {
    qint64 partitionId = 0;
    QString partitionName;
    qint64 visibleVersion = 0;
    QString state;
    QString partitionKey;
    QString range;
    QString distributionKey;
    int buckets = 0;
    int replicationNum = 0;
    QString storageMedium;
    QString cooldownTime;
    QString dataSize;
    qint64 rowCount = 0;
};

QString buildDorisShowPartitionsSql(const QString &dbName,
                                    const QString &tableName,
                                    int limit = 200);
QVector<DorisPartitionInfo> parseDorisPartitions(const QueryResult &result);
QString buildDorisAddRangePartitionSql(const QString &dbName,
                                       const QString &tableName,
                                       const QString &partName,
                                       const QString &lowerOrLessThan,
                                       const QString &upper,
                                       bool isFixedRange,
                                       int buckets = 0);
QString buildDorisDropPartitionSql(const QString &dbName,
                                   const QString &tableName,
                                   const QString &partName,
                                   bool force = false);
QString buildDorisTruncatePartitionSql(const QString &dbName,
                                       const QString &tableName,
                                       const QString &partName);

// ---------------------------------------------------------------------------
// 3. Indexes & Alter Jobs
// ---------------------------------------------------------------------------

enum class DorisIndexType { Inverted, NGramBf, Bitmap };

struct DorisIndexSpec {
    QString indexName;
    QString columnName;
    DorisIndexType type = DorisIndexType::Inverted;
    QString parser = QStringLiteral("unicode");
    bool supportPhrase = false;
    int gramSize = 3;
    int bfSize = 256;
    QString comment;
};

struct DorisAlterJobInfo {
    QString jobId;
    QString tableName;
    QString createTime;
    QString finishTime;
    QString indexName;
    QString transactionId;
    QString state;
    QString msg;
    QString progress;
    QString timeout;
};

QString buildDorisCreateIndexSql(const QString &dbName,
                                 const QString &tableName,
                                 const DorisIndexSpec &spec);
QString buildDorisDropIndexSql(const QString &dbName,
                               const QString &tableName,
                               const QString &indexName);
QString buildDorisBuildIndexSql(const QString &dbName,
                                const QString &tableName,
                                const QString &indexName,
                                const QStringList &partitions = {});
QString buildDorisShowAlterTableSql(const QString &dbName, bool rollup = false);
QVector<DorisAlterJobInfo> parseDorisAlterJobs(const QueryResult &result);
QString buildDorisCancelAlterTableSql(const QString &dbName,
                                      const QString &tableName,
                                      bool rollup = false);

// ---------------------------------------------------------------------------
// 4. Colocate Groups
// ---------------------------------------------------------------------------

struct DorisColocateGroupInfo {
    QString groupId;
    QString groupName;
    QString tableIds;
    int bucketsNum = 0;
    int replicationNum = 0;
    QString distCols;
    bool isStable = false;
    QString errMsg;
};

QString buildDorisShowColocateGroupsSql();
QVector<DorisColocateGroupInfo> parseDorisColocateGroups(const QueryResult &result);
QString buildDorisSetColocateGroupSql(const QString &dbName,
                                      const QString &tableName,
                                      const QString &groupName);

} // namespace quesail
