// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. Workload Groups
// ---------------------------------------------------------------------------

struct DorisWorkloadGroupInfo {
    QString id;
    QString name;
    QString cpuShare;
    QString memoryLimit;
    bool enableMemoryOvercommit = false;
    QString maxConcurrency;
    QString maxQueueSize;
    QString queueTimeoutMs;
    QString cpuHardLimit;
    QString scanThreadNum;
    QString tag;
};

struct DorisWorkloadGroupSpec {
    QString name;
    int cpuShare = 10;
    QString memoryLimit = QStringLiteral("30%");
    bool enableMemoryOvercommit = true;
    int maxConcurrency = 0;
    int maxQueueSize = 0;
    int queueTimeoutMs = 0;
    QString cpuHardLimit;
    int scanThreadNum = 0;
    QString tag;
};

QString buildDorisShowWorkloadGroupsSql();
QVector<DorisWorkloadGroupInfo> parseDorisWorkloadGroups(const QueryResult &result);
QString buildDorisCreateWorkloadGroupSql(const DorisWorkloadGroupSpec &spec,
                                         bool ifNotExists = true);
QString buildDorisAlterWorkloadGroupSql(const DorisWorkloadGroupSpec &spec);
QString buildDorisDropWorkloadGroupSql(const QString &name, bool ifExists = true);

// ---------------------------------------------------------------------------
// 2. Workload Policies
// ---------------------------------------------------------------------------

struct DorisWorkloadPolicyInfo {
    QString id;
    QString name;
    QString conditions;
    QString actions;
    int priority = 0;
    bool enabled = true;
    QString version;
    QString workloadGroup;
};

struct DorisWorkloadPolicySpec {
    QString name;
    QString conditions;
    QString actions;
    int priority = 0;
    bool enabled = true;
    QString workloadGroup;
};

QString buildDorisShowWorkloadPoliciesSql();
QVector<DorisWorkloadPolicyInfo> parseDorisWorkloadPolicies(const QueryResult &result);
QString buildDorisCreateWorkloadPolicySql(const DorisWorkloadPolicySpec &spec,
                                          bool ifNotExists = true);
QString buildDorisDropWorkloadPolicySql(const QString &name, bool ifExists = true);

// ---------------------------------------------------------------------------
// 3. Row Policies
// ---------------------------------------------------------------------------

struct DorisRowPolicyInfo {
    QString policyName;
    QString dbName;
    QString tableName;
    QString type;
    QString filterType;
    QString wherePredicate;
    QString originStmt;
    QString user;
    QString roleName;
};

struct DorisRowPolicySpec {
    QString policyName;
    QString dbName;
    QString tableName;
    bool forRole = false;
    QString principal;
    QString filterType = QStringLiteral("RESTRICTIVE");
    QString filterExpr;
};

QString buildDorisShowRowPoliciesSql(const QString &userOrRole = {});
QVector<DorisRowPolicyInfo> parseDorisRowPolicies(const QueryResult &result);
QString buildDorisCreateRowPolicySql(const DorisRowPolicySpec &spec);
QString buildDorisDropRowPolicySql(const QString &policyName,
                                   const QString &dbName,
                                   const QString &tableName,
                                   bool forRole,
                                   const QString &principal);

// ---------------------------------------------------------------------------
// 4. Audit Log Top Queries
// ---------------------------------------------------------------------------

struct DorisAuditLogQuerySpec {
    int hoursBack = 24;
    qint64 minQueryTimeMs = 1000;
    QString userFilter;
    QString dbFilter;
    QString orderBy = QStringLiteral("query_time");
    int limit = 50;
};

struct DorisAuditLogEntry {
    QString queryId;
    QString time;
    QString user;
    QString db;
    QString state;
    qint64 queryTimeMs = 0;
    qint64 scanBytes = 0;
    qint64 scanRows = 0;
    qint64 returnRows = 0;
    QString stmt;
};

QString buildDorisAuditLogTopSql(const DorisAuditLogQuerySpec &spec);
QVector<DorisAuditLogEntry> parseDorisAuditLogEntries(const QueryResult &result);

} // namespace quesail
