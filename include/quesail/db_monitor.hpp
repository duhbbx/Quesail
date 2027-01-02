// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"
#include "database_types.hpp"
#include "types.hpp"

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct DbSessionInfo {
    QString sessionId;
    QString user;
    QString host;
    QString database;
    QString command;
    QString state;
    qint64 durationMs = 0;
    QString waitEvent;
    QString blockingSessionId;
    QString sqlText;
};

struct DbLockEdge {
    QString blockedSessionId;
    QString blockingSessionId;
    QString waitResource;
    QString waitType;
    qint64 waitMs = 0;
    QString blockedSql;
    QString blockingSql;
};

struct DbBlockingNode {
    QString sessionId;
    QString waitResource;
    QString waitType;
    qint64 waitMs = 0;
    QString sqlText;
    bool cycleDetected = false;
    QVector<DbBlockingNode> children;
};

struct DbSlowQueryEntry {
    QString sqlDigest;
    qint64 execCount = 0;
    double totalTimeMs = 0;
    double maxTimeMs = 0;
    qint64 rowsExamined = 0;
};

struct DbMetricSnapshot {
    qint64 activeConnections = 0;
    qint64 activeQueries = 0;
    double qpsEstimate = 0;
    double bufferHitRatio = -1.0; // Percentage 0.0..100.0, or -1.0 if unavailable
    qint64 blockedSessions = 0;
    qint64 capturedAtUtcMs = 0;
};

struct DbMonitorSnapshot {
    DbMetricSnapshot metrics;
    QVector<DbSessionInfo> sessions;
    QVector<DbLockEdge> locks;
    QVector<DbBlockingNode> blockingTree;
    QVector<DbSlowQueryEntry> slowQueries;
    QStringList warnings;
    bool cancelled = false;
};

QString sessionsQuerySql(DatabaseKind kind);
QString sessionsQuerySql(DatabaseKind kind, const QString &serverVersion);
QString locksQuerySql(DatabaseKind kind);
QString metricsQuerySql(DatabaseKind kind);
QString slowQueriesSql(DatabaseKind kind);

// Validates sessionId strictly (digits only, or sid,serial# digits for Oracle)
// and throws std::invalid_argument if invalid.
QString killSessionSql(DatabaseKind kind, const QString &sessionId, bool queryOnly = true);

bool supportsDbMonitor(DatabaseKind kind);
bool supportsSessionTermination(DatabaseKind kind);

QVector<DbBlockingNode> buildBlockingTree(const QVector<DbLockEdge> &edges);

DbMonitorSnapshot collectDbMonitorSnapshot(const ConnectionProfile &profile,
                                           const Cancellation &cancel = cancellation());

// Executes validated session termination SQL on an independent connection.
// Returns empty string on success, or an error description if execution fails.
// Throws std::invalid_argument if sessionId fails validation.
QString terminateDbSession(const ConnectionProfile &profile, const QString &sessionId,
                           bool queryOnly = true, const Cancellation &cancel = cancellation());

struct AutoRefreshPreset {
    int intervalMs = 0;
    QString label;
};
QVector<AutoRefreshPreset> autoRefreshIntervalPresets();
int clampAutoRefreshIntervalMs(int requestedMs, int minActiveMs = 1000, int maxMs = 3600000);
QString buildCancelQuerySql(DatabaseKind kind, const QString &sessionId, bool queryOnly = true);
bool isAuthenticationFailureError(const QString &error);
bool shouldPauseMonitorAutoRefresh(bool connectionOpen,
                                   const QString &lastError,
                                   int consecutiveErrors,
                                   int maxConsecutiveErrors = 3);
bool isRedshiftServerlessHost(const QString &host);
QString buildRedshiftActiveQueriesSql(bool serverless = true, int maxRows = 500);

struct IdleInTransactionSummary {
    int totalIdleInTxn = 0;
    qint64 maxIdleMs = 0;
    QStringList offendingSessionIds;
    bool exceedsThreshold = false;
};

IdleInTransactionSummary detectIdleInTransactionSessions(const QVector<DbSessionInfo> &sessions,
                                                           qint64 thresholdMs = 60000);
QString buildPostgresIdleInTransactionTimeoutSql(int timeoutMs, bool sessionScope = true);

struct DashboardChartZoomBounds {
    double zoomFactor = 1.0;
    int visibleWindowSeconds = 300;
    bool clamped = false;
};

DashboardChartZoomBounds clampDashboardChartZoom(double requestedZoom,
                                                 int baseWindowSeconds = 300,
                                                 double minZoom = 0.25,
                                                 double maxZoom = 16.0);

QString formatSessionsAsTsvForClipboard(const QVector<DbSessionInfo> &sessions,
                                        bool includeHeader = true);

QString buildOracleLocksAndSessionsCatalogSql();
QStringList extractPostgresRaiseNoticeMessages(const QStringList &serverOutputLines);

double computeSafeNonNegativeCounterDelta(double previousValue, double currentValue);
QString buildOracleBlockingSessionsCatalogSql(bool includeIdleSessions = false);
QString formatRunningQueryElapsedTime(qint64 elapsedMs);
QString buildSafeSessionProcessListSql(DatabaseKind kind);
bool shouldAbortSessionManagerRefresh(const Cancellation &cancel);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::DbMonitorSnapshot)
