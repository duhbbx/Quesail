// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>
#include <QtGlobal>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. DM8 SYSJOB Jobs
// ---------------------------------------------------------------------------

struct DamengJobEntry {
    qint64 jobId = 0;
    QString name;
    bool enabled = false;
    QString creator;
    QString lastRunTime;
    QString lastRunStatus;
    QString lastErrorMessage;
    QString description;
};

QString buildDamengJobsSql(int limit = 200);
QVector<DamengJobEntry> parseDamengJobs(const QueryResult &result);
QString buildDamengRunJobSql(qint64 jobId);
QString buildDamengStartJobSql(const QString &jobName);

// ---------------------------------------------------------------------------
// 2. Tablespaces & Datafiles
// ---------------------------------------------------------------------------

struct DamengTablespaceUsageEntry {
    QString tablespaceName;
    QString fileName;
    double totalMb = 0.0;
    double usedMb = 0.0;
    double freeMb = 0.0;
    double usedPercent = 0.0;
    bool autoExtensible = false;
    QString status;
};

QString buildDamengTablespacesSql();
QVector<DamengTablespaceUsageEntry> parseDamengTablespaces(const QueryResult &result);
QString buildDamengAddDatafileSql(const QString &tablespaceName,
                                  const QString &filePath,
                                  int sizeMb,
                                  bool autoExtend = true,
                                  int nextMb = 100,
                                  int maxSizeMb = 0);
QString buildDamengResizeDatafileSql(const QString &filePath, int newSizeMb);

// ---------------------------------------------------------------------------
// 3. Archive Log Management
// ---------------------------------------------------------------------------

struct DamengArchiveLogEntry {
    qint64 sequence = 0;
    QString archFile;
    QString archDir;
    QString firstTime;
    QString nextTime;
    double sizeMb = 0.0;
    QString status;
};

QString buildDamengArchiveStatusSql();
QString buildDamengArchivedLogsSql(int limit = 100);
QVector<DamengArchiveLogEntry> parseDamengArchivedLogs(const QueryResult &result);
QString buildDamengSwitchLogfileSql();
QString buildDamengDeleteArchiveBeforeSql(const QString &beforeTime);

// ---------------------------------------------------------------------------
// 4. Bounded live fetch helpers
// ---------------------------------------------------------------------------

QVector<DamengJobEntry> fetchDamengJobs(const ConnectionProfile &profile,
                                        int limit = 200,
                                        const Cancellation &cancel = {},
                                        QString *errorOut = nullptr);

QVector<DamengTablespaceUsageEntry> fetchDamengTablespaces(const ConnectionProfile &profile,
                                                           const Cancellation &cancel = {},
                                                           QString *errorOut = nullptr);

QVector<DamengArchiveLogEntry> fetchDamengArchivedLogs(const ConnectionProfile &profile,
                                                       int limit = 100,
                                                       const Cancellation &cancel = {},
                                                       QString *errorOut = nullptr);

} // namespace quesail
