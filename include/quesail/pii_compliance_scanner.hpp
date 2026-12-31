// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

namespace quesail {

/**
 * Categories of residual sensitive data detected by the privacy compliance scanner.
 */
enum class ComplianceFindingKind {
    ChinaMobilePhone,
    ChinaIdCard,
    BankCard,
    Email,
    JwtToken,
    PrivateKey,
    CloudApiKey,
    PlaintextCredential,
    CustomRegex
};

/**
 * Risk severity assigned to each compliance finding kind.
 */
enum class ComplianceRiskLevel {
    Low,
    Medium,
    High,
    Critical
};

/**
 * Bounded read-only scan configuration for residual sensitive data detection.
 */
struct ComplianceScanOptions {
    int sampleRowsPerTable = 100;
    int maxTables = 200;
    int maxCellBytes = 4096;
    bool scanPii = true;
    bool scanSecrets = true;
    bool ignorePlaceholderEmails = true;
    bool ignorePasswordHashes = true;
    QString customRegex;
    QString customRuleLabel;
};

/**
 * Aggregated sensitive data finding for a single table column and finding kind.
 * Samples are always redacted before storage or export.
 */
struct ComplianceFinding {
    QString schema;
    QString table;
    QString column;
    ComplianceFindingKind kind = ComplianceFindingKind::CustomRegex;
    ComplianceRiskLevel risk = ComplianceRiskLevel::Medium;
    qint64 matchedRows = 0;
    qint64 sampledRows = 0;
    double hitRate = 0.0;
    QStringList maskedSamples;
    QString remediationSql;
};

/**
 * Full report emitted by a bounded compliance & residual sensitive data scan.
 */
struct ComplianceScanReport {
    QString connectionLabel;
    QString database;
    QString schema;
    QString generatedAtIso;
    int tablesScanned = 0;
    int columnsScanned = 0;
    qint64 rowsSampled = 0;
    QVector<ComplianceFinding> findings;
    int criticalCount = 0;
    int highCount = 0;
    int mediumCount = 0;
    int lowCount = 0;
    QStringList warnings;
    QString error;
    bool cancelled = false;
};

QString complianceFindingKindKey(ComplianceFindingKind kind);
QString complianceFindingKindLabel(ComplianceFindingKind kind);
QString complianceRiskLevelKey(ComplianceRiskLevel risk);
QString complianceRiskLevelLabel(ComplianceRiskLevel risk);
ComplianceRiskLevel complianceFindingRiskLevel(ComplianceFindingKind kind);

/**
 * Validates an 18-digit Chinese Resident Identity Card number using exact
 * ISO 7064 MOD 11-2 checksum weights and leap-year-safe calendar validation.
 */
bool isValidChinaIdCardChecksum(const QString &id18);

/**
 * Validates a 13-19 digit bank card number using the Luhn checksum and major
 * BIN prefixes (3, 4, 5, 62). Optional space/hyphen group separators are tolerated.
 */
bool isValidLuhnBankCard(const QString &digits);

/**
 * Detects unique compliance finding kinds present in a single cell value.
 * Never returns raw sensitive substrings.
 */
QVector<ComplianceFindingKind> detectCellComplianceFindings(
    const QString &columnName,
    const QString &cellText,
    const ComplianceScanOptions &options = {});

/**
 * Redacts a raw sensitive value or cell snippet into a safe preview token with
 * zero raw credential/secret leakage.
 */
QString redactComplianceSample(const QString &raw, ComplianceFindingKind kind);

/**
 * Builds a transaction-wrapped dialect-specific UPDATE anonymization statement
 * for a single table column and finding kind.
 */
QString buildInPlaceMaskingSql(DatabaseKind kind,
                               const QString &schema,
                               const QString &table,
                               const QString &column,
                               ComplianceFindingKind findingKind);

/**
 * Assembles a single transaction-wrapped anonymization script for multiple findings.
 */
QString buildBatchInPlaceMaskingSql(DatabaseKind kind,
                                    const QVector<ComplianceFinding> &findings);

/**
 * Executes a bounded read-only residual sensitive data scan across user tables.
 * Guaranteed to never embed raw sensitive values in samples, warnings, or errors.
 */
ComplianceScanReport runPiiComplianceScan(
    Database &db,
    const ConnectionProfile &profile,
    const QString &schemaFilter,
    const ComplianceScanOptions &options,
    const Cancellation &cancel,
    std::function<void(int, int, const QString &)> progress = {});

/**
 * Renders a redacted compliance report as Markdown suitable for audit sign-off.
 */
QString renderComplianceReportMarkdown(const ComplianceScanReport &report);

/**
 * Renders a redacted compliance report as indented JSON.
 */
QString renderComplianceReportJson(const ComplianceScanReport &report);

/**
 * Persists redacted metadata-only compliance report summaries (no samples or SQL)
 * into LocalStore so SemanticGraph Layer 3 governance badges survive restarts.
 */
void recordComplianceScanReport(const QString &storePath,
                                const QString &profileId,
                                const ComplianceScanReport &report);

/**
 * Loads persisted (profileId, ComplianceScanReport) summaries from LocalStore.
 */
QVector<QPair<QString, ComplianceScanReport>> loadLatestComplianceReports(const QString &storePath);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::ComplianceFindingKind)
Q_DECLARE_METATYPE(quesail::ComplianceRiskLevel)
Q_DECLARE_METATYPE(quesail::ComplianceFinding)
Q_DECLARE_METATYPE(quesail::ComplianceScanReport)
