// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/doris_dba.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct DorisAsyncMvInfo {
    QString id;
    QString name;
    QString jobName;
    QString state;
    QString schemaChangeDetail;
    QString refreshState;
    QString refreshInfo;
    QString querySql;
    QString mvPartitionInfo;
    bool syncWithBaseTables = false;
    QString lastRefreshTime;
    QString errorMsg;
};

struct DorisMvTaskInfo {
    QString taskId;
    QString jobName;
    QString createTime;
    QString startTime;
    QString finishTime;
    qint64 durationMs = 0;
    QString status;
    QString executeSql;
    QString errorMsg;
    QString progress;
    QString refreshedPartitions;
};

struct DorisAsyncMvCreateSpec {
    QString dbName;
    QString mvName;
    QString buildMode = QStringLiteral("IMMEDIATE");
    QString refreshMethod = QStringLiteral("AUTO");
    QString refreshTrigger = QStringLiteral("ON MANUAL");
    int scheduleIntervalValue = 1;
    QString scheduleIntervalUnit = QStringLiteral("HOUR");
    QString partitionBy;
    QString distributedBy;
    int buckets = 8;
    int replicationNum = 1;
    QString querySql;
    QString comment;
};

QString buildDorisShowAsyncMvsSql(const QString &dbName = {});
QVector<DorisAsyncMvInfo> parseDorisAsyncMvs(const QueryResult &result);

QString buildDorisShowMvTasksSql(const QString &mvJobOrName = {}, int limit = 100);
QVector<DorisMvTaskInfo> parseDorisMvTasks(const QueryResult &result);

QString buildDorisCreateAsyncMvSql(const DorisAsyncMvCreateSpec &spec);
QString buildDorisRefreshMvSql(const QString &dbName,
                               const QString &mvName,
                               bool complete,
                               const QStringList &partitions = {});
QString buildDorisPauseMvSql(const QString &dbName, const QString &mvName);
QString buildDorisResumeMvSql(const QString &dbName, const QString &mvName);
QString buildDorisCancelMvTaskSql(const QString &dbName,
                                  const QString &mvName,
                                  const QString &taskName = {});
QString buildDorisDropAsyncMvSql(const QString &dbName,
                                 const QString &mvName,
                                 bool ifExists = true);

} // namespace quesail
