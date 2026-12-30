// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

namespace quesail {

struct ClusterMemberEndpoint {
    QString nodeName;
    QString host;
    int port = 0;
    QString role;
};

struct ClusterBroadcastPreset {
    QString label;
    QString sql;
};

struct ClusterSqlTarget {
    QString label;
    QString host;
    int port = 5432;
    QString role;
    ConnectionProfile profile;
};

struct ClusterSqlNodeOutcome {
    QString targetLabel;
    QString endpoint;
    QString role;
    bool succeeded = false;
    qint64 durationMs = 0;
    qint64 affectedRows = 0;
    QStringList columns;
    QVector<QVector<QVariant>> rows;
    bool truncated = false;
    QString error;
};

struct ClusterSqlBroadcastResult {
    QString sql;
    QVector<ClusterSqlNodeOutcome> outcomes;
    int succeededCount = 0;
    int failedCount = 0;
    bool cancelled = false;
    qint64 totalDurationMs = 0;
};

// Returns true for SQL engines supporting multi-node concurrent broadcast execution.
bool supportsClusterBroadcast(DatabaseKind kind);

// Returns engine-appropriate diagnostic preset SQL statements.
QVector<ClusterBroadcastPreset> clusterBroadcastPresetsFor(DatabaseKind kind);

// Detects write/DDL/admin statements so the UI can warn before broadcasting across multiple nodes.
bool isPotentiallyDestructiveBroadcastSql(const QString &sql);

// Resolves target nodes from profile URL/host CSV plus discovered cluster member endpoints.
QVector<ClusterSqlTarget> resolveGenericClusterTargets(
    const ConnectionProfile &profile,
    const QVector<ClusterMemberEndpoint> &discovered = {});

// Executes SQL concurrently across all target nodes with cancellation and bounded result limits.
ClusterSqlBroadcastResult executeClusterSqlBroadcast(
    const QVector<ClusterSqlTarget> &targets,
    const QString &sql,
    const Cancellation &cancel = cancellation(),
    int maxConcurrency = 4,
    QueryLimits perNodeLimits = {200, 512 * 1024, 4096});

QString formatClusterBroadcastCsv(const ClusterSqlBroadcastResult &result);
QString formatClusterBroadcastJson(const ClusterSqlBroadcastResult &result);

} // namespace quesail
