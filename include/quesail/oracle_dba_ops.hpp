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
// 1. Tablespaces & Datafiles
// ---------------------------------------------------------------------------

struct OracleTablespaceUsageEntry {
    QString tablespaceName;
    QString fileName;
    double totalMb = 0.0;
    double usedMb = 0.0;
    double freeMb = 0.0;
    double usedPercent = 0.0;
    bool autoExtensible = false;
    QString contents;
    QString status;
};

QString buildOracleTablespacesSql();
QVector<OracleTablespaceUsageEntry> parseOracleTablespaces(const QueryResult &result);
QString buildOracleAddDatafileSql(const QString &tablespaceName,
                                  const QString &filePath,
                                  int sizeMb,
                                  bool autoExtend = true,
                                  int nextMb = 100,
                                  int maxSizeMb = 0);
QString buildOracleResizeDatafileSql(const QString &filePath, int newSizeMb);

// ---------------------------------------------------------------------------
// 2. Scheduler Jobs (DBA_SCHEDULER_JOBS)
// ---------------------------------------------------------------------------

enum class OracleSchedulerJobAction {
    Run,
    Enable,
    Disable
};

struct OracleSchedulerJobEntry {
    QString owner;
    QString jobName;
    QString jobType;
    QString state;
    bool enabled = false;
    QString lastStartDate;
    QString nextRunDate;
    qint64 runCount = 0;
    qint64 failureCount = 0;
};

QString buildOracleSchedulerJobsSql(const QString &ownerSchema = {}, int limit = 200);
QVector<OracleSchedulerJobEntry> parseOracleSchedulerJobs(const QueryResult &result);
QString buildOracleSchedulerJobActionSql(const QString &owner,
                                         const QString &jobName,
                                         OracleSchedulerJobAction action);

// ---------------------------------------------------------------------------
// 3. AWR / ASH Wait Events
// ---------------------------------------------------------------------------

struct OracleWaitEventEntry {
    QString eventName;
    QString waitClass;
    qint64 totalWaits = 0;
    double timeWaitedMs = 0.0;
    double avgWaitMs = 0.0;
    QString source;
};

QString buildOracleSystemWaitEventsSql(int limit = 50);
QString buildOracleAshWaitSummarySql(int minutesBack = 15, int limit = 50);
QVector<OracleWaitEventEntry> parseOracleWaitEvents(const QueryResult &result,
                                                    const QString &source = QStringLiteral("SYSTEM_EVENT"));

// ---------------------------------------------------------------------------
// 4. RMAN Backup Wizard (credential-free script generator)
// ---------------------------------------------------------------------------

enum class OracleRmanBackupLevel {
    Full,
    IncrementalLevel0,
    IncrementalLevel1
};

struct OracleRmanBackupOptions {
    OracleRmanBackupLevel level = OracleRmanBackupLevel::Full;
    bool compressedBackupset = true;
    bool includeArchiveLog = true;
    bool deleteInputArchiveLog = false;
    bool includeControlFile = true;
    int channels = 2;
    int retentionRecoveryWindowDays = 7;
    QString formatPattern;
    QString tag;
    bool validateOnly = false;
};

QString buildOracleRmanBackupScript(const OracleRmanBackupOptions &opt);

// ---------------------------------------------------------------------------
// 5. Bounded live fetch helpers
// ---------------------------------------------------------------------------

QVector<OracleTablespaceUsageEntry> fetchOracleTablespaces(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<OracleSchedulerJobEntry> fetchOracleSchedulerJobs(
    const ConnectionProfile &profile,
    const QString &ownerSchema = {},
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<OracleWaitEventEntry> fetchOracleSystemWaitEvents(
    const ConnectionProfile &profile,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<OracleWaitEventEntry> fetchOracleAshWaitSummary(
    const ConnectionProfile &profile,
    int minutesBack = 15,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
