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
// 1. SQL Server Agent Jobs
// ---------------------------------------------------------------------------

struct SqlServerAgentJobEntry {
    QString jobId;
    QString name;
    bool enabled = false;
    QString category;
    QString description;
    QString lastRunStatus;
    QString lastRunTime;
    int lastRunDurationSec = 0;
};

QString buildSqlServerAgentJobsSql(int limit = 200);
QVector<SqlServerAgentJobEntry> parseSqlServerAgentJobs(const QueryResult &result);
QString buildSqlServerStartAgentJobSql(const QString &jobName, const QString &stepName = {});
QString buildSqlServerStopAgentJobSql(const QString &jobName);

// ---------------------------------------------------------------------------
// 2. Always On Availability Groups (AG)
// ---------------------------------------------------------------------------

struct SqlServerAgReplicaStatus {
    QString groupName;
    QString replicaServerName;
    bool isLocal = false;
    QString role;
    QString operationalState;
    QString connectedState;
    QString syncHealth;
    QString lastCommitTime;
    QString availabilityMode;
    QString failoverMode;
};

QString buildSqlServerAlwaysOnAgSql();
QVector<SqlServerAgReplicaStatus> parseSqlServerAlwaysOnAg(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Live Blocking Chain
// ---------------------------------------------------------------------------

struct SqlServerBlockingSessionEntry {
    int sessionId = 0;
    int blockingSessionId = 0;
    QString loginName;
    QString hostName;
    QString databaseName;
    QString waitType;
    qint64 waitTimeMs = 0;
    QString status;
    QString command;
    QString sqlText;
    bool isHeadBlocker = false;
};

QString buildSqlServerBlockingChainSql(int limit = 200);
QVector<SqlServerBlockingSessionEntry> parseSqlServerBlockingChain(const QueryResult &result);
QString buildSqlServerKillSessionSql(int spid);

// ---------------------------------------------------------------------------
// 4. Bounded live fetch helpers
// ---------------------------------------------------------------------------

QVector<SqlServerAgentJobEntry> fetchSqlServerAgentJobs(
    const ConnectionProfile &profile,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SqlServerAgReplicaStatus> fetchSqlServerAlwaysOnAg(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SqlServerBlockingSessionEntry> fetchSqlServerBlockingChain(
    const ConnectionProfile &profile,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
