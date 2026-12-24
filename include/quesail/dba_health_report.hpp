// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

/**
 * Severity classification for a single DBA health inspection check.
 */
enum class DbaCheckSeverity {
    Pass,
    Info,
    Warn,
    Critical
};

/**
 * Logical domain category for DBA health inspection checks.
 */
enum class DbaCheckCategory {
    Connectivity,
    Performance,
    Locks,
    Storage,
    ReplicationBackup,
    SecurityParams
};

/**
 * Result of a single health inspection check item.
 */
struct DbaCheckItem {
    DbaCheckCategory category = DbaCheckCategory::Connectivity;
    QString title;
    DbaCheckSeverity severity = DbaCheckSeverity::Info;
    QString metricSummary;
    QString detail;
    QString remediationSql;
};

/**
 * Aggregated cross-database DBA health inspection report.
 */
struct DbaHealthReport {
    QString engineName;
    QString connectionLabel;
    QString generatedAtIso;
    int healthScore = 100;
    int passCount = 0;
    int infoCount = 0;
    int warnCount = 0;
    int criticalCount = 0;
    QVector<DbaCheckItem> items;
};

/**
 * Declarative specification for a bounded read-only health check query.
 */
struct DbaHealthCheckSpec {
    DbaCheckCategory category = DbaCheckCategory::Connectivity;
    QString title;
    QString sql;
    QString remediationSql;
};

QString dbaCheckSeverityKey(DbaCheckSeverity severity);
QString dbaCheckSeverityLabel(DbaCheckSeverity severity);
QString dbaCheckCategoryKey(DbaCheckCategory category);
QString dbaCheckCategoryLabel(DbaCheckCategory category);

/**
 * Formats a connection label safe for reports and logs (never includes raw passwords).
 */
QString sanitizeHealthConnectionLabel(const ConnectionProfile &profile);

/**
 * Replaces explicit secrets and common password-assignment literals with "<PASSWORD>".
 */
QString redactSensitiveText(const QString &input, const QString &secret = {});

/**
 * Computes an overall health score clamped to [0, 100].
 * Pass/Info deduct 0, Warn deducts 8, Critical deducts 22.
 */
int computeDbaHealthScore(const QVector<DbaCheckItem> &items);

/**
 * Recomputes pass/info/warn/critical counts and healthScore from report.items.
 */
void finalizeDbaHealthReportCounts(DbaHealthReport &report);

/**
 * Returns a bounded read-only health check plan tailored to the target database engine.
 */
QVector<DbaHealthCheckSpec> buildDbaHealthCheckPlan(DatabaseKind kind);

/**
 * Executes a bounded live DBA health inspection on the calling (worker) thread.
 * Permission or missing-extension errors are recorded as Info rather than crashing.
 */
DbaHealthReport runDbaHealthInspection(const ConnectionProfile &profile,
                                       const Cancellation &cancel = {});

/**
 * Builds a deterministic demo health report covering all 6 categories and 4 severities.
 */
DbaHealthReport buildDemoDbaHealthReport(const ConnectionProfile &profile);

/**
 * Renders a health report as clean UTF-8 Markdown with remediation SQL blocks.
 */
QString renderDbaHealthReportMarkdown(const DbaHealthReport &report);

/**
 * Renders a health report as self-contained, HTML-escaped, printable HTML.
 */
QString renderDbaHealthReportHtml(const DbaHealthReport &report);

} // namespace quesail
