// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "database.hpp"
#include "database_types.hpp"

#include <QHash>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

constexpr bool supportsServerDashboard(DatabaseKind kind) {
    if (kind == DatabaseKind::Unknown)
        return false;
    if (isNonDatabaseConnection(kind) || isCommandDatabase(kind))
        return false;
    if (kind == DatabaseKind::Tdengine || kind == DatabaseKind::IoTDb ||
        kind == DatabaseKind::CnosDb || kind == DatabaseKind::QuestDb ||
        kind == DatabaseKind::ManticoreSearch)
        return false;
    return true;
}

enum class DashboardKpiIcon {
    Qps,
    Connections,
    Threads,
    NetworkIn,
    NetworkOut,
    SlowQuery,
    Uptime,
    CacheHit,
    Storage,
    Latency,
    Lock,
    Transactions
};

enum class DashboardUnit {
    Number,
    RatePerSec,
    BytesPerSec,
    Bytes,
    Percent,
    DurationSec,
    Milliseconds
};

struct DashboardKpiCard {
    QString id;
    QString title;
    QString value;
    QString subtitle;
    DashboardKpiIcon icon = DashboardKpiIcon::Qps;
};

struct DashboardSeriesSample {
    QString id;
    QString label;
    double value = 0.0;
    int colorSlot = 0;
};

struct DashboardChartSpec {
    QString id;
    QString title;
    DashboardUnit unit = DashboardUnit::Number;
    QVector<DashboardSeriesSample> series;
};

struct DashboardStatusVariable {
    QString name;
    QString value;
};

struct ServerDashboardCounters {
    QHash<QString, double> values;
    qint64 capturedAtUtcMs = 0;
};

struct ServerDashboardSnapshot {
    QString serverVersion;
    qint64 capturedAtUtcMs = 0;
    double probeLatencyMs = 0.0;
    QVector<DashboardKpiCard> kpiCards;
    QVector<DashboardChartSpec> charts;
    QString statusSectionTitle;
    QVector<DashboardStatusVariable> statusVariables;
    ServerDashboardCounters nextCounters;
    QStringList warnings;
    QString error;
    bool cancelled = false;
};

QString formatDashboardBytes(double bytes);
QString formatDashboardRate(double value, DashboardUnit unit);
QString formatDashboardUptime(qint64 seconds);

QString buildPostgresDashboardActivitySql(DatabaseKind kind);

// Pure snapshot builders (exposed for deterministic unit testing).
ServerDashboardSnapshot buildMySqlDashboardSnapshot(
    const QHash<QString, QString> &statusVars,
    const QHash<QString, QString> &sysVars,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs = 0.0);

ServerDashboardSnapshot buildPostgresDashboardSnapshot(
    const QHash<QString, double> &counters,
    const QHash<QString, QString> &settingsVars,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs = 0.0);

ServerDashboardSnapshot buildOracleDashboardSnapshot(
    const QHash<QString, double> &counters,
    const QHash<QString, QString> &params,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs = 0.0);

ServerDashboardSnapshot buildSqlServerDashboardSnapshot(
    const QHash<QString, double> &counters,
    const QHash<QString, QString> &configs,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs = 0.0);

ServerDashboardSnapshot buildClickHouseDashboardSnapshot(
    const QHash<QString, double> &metrics,
    const QHash<QString, QString> &rawVars,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs = 0.0);

ServerDashboardSnapshot collectServerDashboardSnapshot(
    const ConnectionProfile &profile,
    const ServerDashboardCounters &previousCounters = {},
    const Cancellation &cancel = cancellation());

} // namespace quesail

Q_DECLARE_METATYPE(quesail::ServerDashboardSnapshot)
