// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"
#include "quesail/xlsx_codec.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

namespace quesail {

struct CatalogNode;

enum class MultiQuerySqlMode { Raw, AutoConvert, CustomOverride };
enum class MultiQueryFailurePolicy { ContinueOnError, FailFast };
enum class MultiQueryConversionStatus { Direct, Equivalent, Degraded, ManualRequired, Failed, Custom };
enum class MultiQueryTargetState { Pending, Authenticating, Connecting, Running, Succeeded, Failed, Cancelled, Skipped };

struct MultiQueryScopeCapabilities {
    bool supportsDatabase = false;
    bool supportsSchema = false;
};

struct MultiQueryTargetSpec {
    QString targetId;
    QString profileId;
    QString profileName;
    DatabaseKind driver = DatabaseKind::SQLite;
    ConnectionEnvironment environment = ConnectionEnvironment::Unspecified;
    bool readOnly = false;
    bool allowReadOnlyWriteOverride = false;
    QString database;
    QString schema;
    bool enabled = true;
    MultiQuerySqlMode sqlMode = MultiQuerySqlMode::AutoConvert;
    QString customSql;
    int timeoutMs = 30000;
};

struct MultiQueryOptions {
    DatabaseKind sourceDialect = DatabaseKind::MySQL;
    bool autoConvertHeterogeneous = true;
    bool readOnlyGuard = true;
    bool allowDegradedConversion = false;
    bool perTargetTransaction = false;
    MultiQueryFailurePolicy failurePolicy = MultiQueryFailurePolicy::ContinueOnError;
    int maxConcurrency = 4;
    int maxConcurrencyPerConnection = 2;
    bool reuseSessionPerConnection = true;
    int maxRowsPerTarget = 1000;
    qint64 maxTotalCachedBytes = 64LL * 1024 * 1024;
    bool caseInsensitiveColumnMerge = true;
};

struct MultiQueryPreparedTarget {
    QString targetId;
    QString profileId;
    QString profileName;
    DatabaseKind driver = DatabaseKind::SQLite;
    ConnectionEnvironment environment = ConnectionEnvironment::Unspecified;
    bool readOnly = false;
    bool allowReadOnlyWriteOverride = false;
    QString database;
    QString schema;
    int timeoutMs = 30000;
    QString resolvedSql;
    int statementCount = 0;
    MultiQueryConversionStatus conversionStatus = MultiQueryConversionStatus::Direct;
    QString conversionSummary;
    QStringList conversionNotes;
    QStringList conversionDiagnostics;
    bool hasWriteOrDdl = false;
    bool blocked = false;
    QString blockedReason;
    bool requiresProductionConfirmation = false;
    QString safetySummary;
};

struct MultiQueryPlan {
    QVector<MultiQueryPreparedTarget> targets;
    int runnableCount = 0;
    int blockedCount = 0;
    int productionWriteCount = 0;
    int conversionReviewCount = 0;
    QStringList warnings;
};

struct MultiQueryTargetOutcome {
    QString targetId;
    QString profileId;
    QString profileName;
    DatabaseKind driver = DatabaseKind::SQLite;
    QString database;
    QString schema;
    MultiQueryTargetState state = MultiQueryTargetState::Pending;
    QString executedSql;
    qint64 elapsedMs = 0;
    int executedStatements = 0;
    qint64 affectedRows = 0;
    qint64 totalRows = 0;
    bool truncatedByLimit = false;
    bool truncatedByMemoryBudget = false;
    qint64 cachedBytes = 0;
    QString error;
    QStringList warnings;
    QVector<QueryResult> results;
};

enum class MultiQueryDiffKind { Match, ValueDiff, NullVsEmpty, MissingColumn, RowCountDiff };

struct MultiQueryDiffEntry {
    int rowIndex = -1;
    QString columnName;
    QString baselineValue;
    QString targetValue;
    MultiQueryDiffKind kind = MultiQueryDiffKind::Match;
};

struct MultiQueryDiffTargetSummary {
    QString targetId;
    QString profileName;
    DatabaseKind driver = DatabaseKind::SQLite;
    QString database;
    QString schema;
    bool isBaseline = false;
    bool comparable = false;
    QString statusNote;
    int baselineRows = 0;
    int targetRows = 0;
    int differingCells = 0;
    int nullVsEmptyCells = 0;
    QStringList missingColumns;
    QStringList extraColumns;
    QVector<MultiQueryDiffEntry> samples;
};

struct MultiQueryDiffSummary {
    QString baselineTargetId;
    QString baselineName;
    bool valid = false;
    int comparedTargets = 0;
    int matchingTargets = 0;
    int differingTargets = 0;
    QVector<MultiQueryDiffTargetSummary> targets;
};

struct MultiQueryPreset {
    QString id;
    QString name;
    QString masterSql;
    MultiQueryOptions options;
    QVector<MultiQueryTargetSpec> targets;
};

struct MultiQueryNamespaceEntry {
    QString database;
    QString schema;
};

struct MultiQueryNamespaceListResult {
    QVector<MultiQueryNamespaceEntry> entries;
    QString error;
    bool cancelled = false;
};

bool supportsMultiQuerySql(DatabaseKind kind);
MultiQueryScopeCapabilities multiQueryScopeCapabilities(DatabaseKind kind);
QString makeMultiQueryTargetId(const QString &profileId,
                               const QString &database = {},
                               const QString &schema = {});
QString multiQueryTargetNamespaceLabel(const QString &database, const QString &schema);
QString multiQueryTargetDisplayName(const QString &profileName,
                                    const QString &database,
                                    const QString &schema);
bool supportsMultiQueryInSessionDatabaseSwitch(DatabaseKind kind);
QString multiQuerySessionReuseKey(const ConnectionProfile &profile,
                                  const MultiQueryPreparedTarget &prepared,
                                  const MultiQueryOptions &options);
bool matchesMultiQueryNamespacePattern(const QString &text, const QString &pattern);
QVector<MultiQueryNamespaceEntry> extractMultiQueryNamespacesFromCatalog(
    DatabaseKind driver,
    const QVector<CatalogNode> &nodes,
    const QString &databaseFilter = {},
    bool wantSchemas = false);
MultiQueryNamespaceListResult listMultiQueryNamespaces(
    const ConnectionProfile &authenticatedProfile,
    const QString &databaseFilter = {},
    bool wantSchemas = false,
    const Cancellation &cancel = {});
QString multiQueryConversionStatusLabel(MultiQueryConversionStatus status);
QString multiQueryTargetStateLabel(MultiQueryTargetState state);
QString multiQueryDiffKindLabel(MultiQueryDiffKind kind);

bool isMultiQueryWriteOrDdlSql(DatabaseKind kind, const QString &sql);

// Planning invokes sql::compiler::convertSql for heterogeneous targets; callers on
// Qt worker threads should configure QThread::setStackSize(sql::compiler::workerStackBytes).
MultiQueryPlan prepareMultiQueryPlan(const QString &masterSql,
                                     const QVector<MultiQueryTargetSpec> &targets,
                                     const MultiQueryOptions &options,
                                     const Cancellation &cancel = {});

MultiQueryTargetOutcome executeMultiQueryTarget(
    const ConnectionProfile &authenticatedProfile,
    const MultiQueryPreparedTarget &prepared,
    const MultiQueryOptions &options,
    const Cancellation &targetCancel,
    const Cancellation &globalCancel,
    const std::shared_ptr<std::atomic<qint64>> &sharedCachedBytes = {});

QVector<MultiQueryTargetOutcome> executeMultiQueryBatch(
    const QVector<ConnectionProfile> &authenticatedProfiles,
    const MultiQueryPlan &plan,
    const MultiQueryOptions &options,
    const Cancellation &globalCancel,
    const std::function<void(const QString &targetId, MultiQueryTargetState state)> &onStateChanged = {},
    const std::function<void(const MultiQueryTargetOutcome &outcome)> &onTargetCompleted = {},
    const QVector<Cancellation> &perTargetCancellations = {});

QueryResult buildUnifiedMultiQueryResult(const QVector<MultiQueryTargetOutcome> &outcomes,
                                         bool caseInsensitiveColumns = true,
                                         int maxTotalRows = 50000);

MultiQueryDiffSummary buildMultiQueryDiff(const QVector<MultiQueryTargetOutcome> &outcomes,
                                          const QString &baselineTargetId = {},
                                          bool caseInsensitiveColumns = true,
                                          int maxDiffEntriesPerTarget = 200);

QVector<XlsxSheetData> buildMultiQueryXlsxSheets(const QVector<MultiQueryTargetOutcome> &outcomes,
                                                 const QueryResult &unifiedResult,
                                                 const MultiQueryDiffSummary &diffSummary);

// Presets intentionally omit all credentials/passwords.
QJsonObject serializeMultiQueryPreset(const MultiQueryPreset &preset);
MultiQueryPreset parseMultiQueryPreset(const QJsonObject &obj, QString *error = nullptr);
QJsonArray serializeMultiQueryPresets(const QVector<MultiQueryPreset> &presets);
QVector<MultiQueryPreset> parseMultiQueryPresets(const QJsonArray &array);
QVector<MultiQueryPreset> loadMultiQueryPresetsFile(const QString &path, QString *error = nullptr);
bool saveMultiQueryPresetsFile(const QString &path,
                               const QVector<MultiQueryPreset> &presets,
                               QString *error = nullptr);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::MultiQuerySqlMode)
Q_DECLARE_METATYPE(quesail::MultiQueryFailurePolicy)
Q_DECLARE_METATYPE(quesail::MultiQueryConversionStatus)
Q_DECLARE_METATYPE(quesail::MultiQueryTargetState)
Q_DECLARE_METATYPE(quesail::MultiQueryTargetSpec)
Q_DECLARE_METATYPE(quesail::MultiQueryOptions)
Q_DECLARE_METATYPE(quesail::MultiQueryPreparedTarget)
Q_DECLARE_METATYPE(quesail::MultiQueryPlan)
Q_DECLARE_METATYPE(quesail::MultiQueryTargetOutcome)
Q_DECLARE_METATYPE(quesail::MultiQueryDiffSummary)
Q_DECLARE_METATYPE(quesail::MultiQueryNamespaceEntry)
Q_DECLARE_METATYPE(quesail::MultiQueryNamespaceListResult)
