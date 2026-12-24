// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/db_monitor.hpp"
#include "quesail/server_dashboard.hpp"

#include <QHash>
#include <QString>
#include <QVector>

namespace quesail {

void collectCassandraMonitorSnapshot(Database &db, const ConnectionProfile &profile,
                                     const Cancellation &cancel, DbMonitorSnapshot &snapshot);

ServerDashboardSnapshot buildCassandraDashboardSnapshot(
    const QHash<QString, QString> &localInfo,
    const QVector<QHash<QString, QString>> &peers,
    const QHash<QString, double> &metrics,
    const QHash<QString, QString> &settings,
    const ServerDashboardCounters &previousCounters,
    qint64 nowUtcMs,
    const QString &version,
    double latencyMs);

ServerDashboardSnapshot collectCassandraDashboardSnapshot(
    Database &db, const ConnectionProfile &profile,
    const ServerDashboardCounters &previousCounters,
    qint64 nowUtcMs, const QString &version, double latencyMs,
    const Cancellation &cancel);

} // namespace quesail
