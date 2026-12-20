// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/types.hpp"

#include <QMetaType>
#include <QString>
#include <QVector>

namespace quesail {

/**
 * Health inspection domain categories.
 */
enum class InspectionCategory {
    Configuration,
    Performance,
    LocksAndSessions,
    StorageAndBloat,
    SecurityCompliance
};

/**
 * Finding severity levels ordered from healthy pass to critical risk.
 */
enum class InspectionSeverity { Pass, Info, Warning, Critical };

/**
 * Single health inspection check result.
 */
struct InspectionFinding {
    InspectionCategory category = InspectionCategory::Configuration;
    InspectionSeverity severity = InspectionSeverity::Pass;
    QString title;
    QString detail;
    QString recommendation;
    QString metricValue;
};

/**
 * Aggregated database health inspection report.
 */
struct HealthInspectionReport {
    QString connectionId;
    QString connectionName;
    DatabaseKind driver = DatabaseKind::Unknown;
    QString capturedAtUtcIso;
    int score = 100;
    bool cancelled = false;
    QVector<InspectionFinding> findings;
    QString summary;
    QString error;
};

QString inspectionCategoryLabel(InspectionCategory category);
QString inspectionSeverityLabel(InspectionSeverity severity);

HealthInspectionReport evaluateOfflineHealthChecks(const ConnectionProfile &profile,
                                                   const DbMonitorSnapshot &snapshot,
                                                   qint64 pingMs = -1);

HealthInspectionReport runDatabaseHealthInspection(const ConnectionProfile &profile,
                                                   const Cancellation &cancel = quesail::cancellation());

QString formatHealthInspectionMarkdown(const HealthInspectionReport &report);
QString formatHealthInspectionHtml(const HealthInspectionReport &report);
QString buildHealthInspectionAiPrompt(const HealthInspectionReport &report);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::InspectionCategory)
Q_DECLARE_METATYPE(quesail::InspectionSeverity)
Q_DECLARE_METATYPE(quesail::HealthInspectionReport)
