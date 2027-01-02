// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>
#include <QStringList>
#include <QVector>
#include <limits>

namespace quesail {
enum class TimedOperation {
    UiEventLoopDelay,
    QueryExecute,
    SqlAnalyze,
    Explain,
    ApplyQueryResults,
    QueryFirstRows,
    ApplyQueryDetails,
    OpenConnection,
    TestConnection,
    LoadCatalog,
    ApplyCatalog,
    LoadMetadataCache,
    RefreshMetadata,
    ReadTableData,
    ApplyTableData,
    SaveTableData,
    ReadTableDefinition,
    SaveTableDefinition,
    ReadSourceDefinition,
    SaveSourceDefinition,
    SqlFormat,
    SqlConvert,
    SqlOptimize,
    ErImport,
    ErLayout,
    ErDisplay,
    ErExport,
    BackupOrRestore,
    ReadSqlFile,
    DisplaySqlFile,
    SwitchWorkspaceTab,
    SwitchScriptRepo,
    ResultGridRender,
    SchemaTreeExpand,
    SqlCompletion,
    SqlDiagnostics,
    StartupPhase,
    ShutdownPhase,
    SessionRestore
};

inline constexpr int operationLogMaxEntries = 512;
inline constexpr int operationLogMaxFileBytes = 128 * 1024;
inline constexpr int operationBreadcrumbMaxEntries = 128;

void setOperationLoggingEnabled(bool enabled);
bool operationLoggingEnabled();
void setOperationLogThresholdMs(qint64 thresholdMs);
qint64 operationLogThresholdMs();

QString timedOperationKey(TimedOperation operation);
void recordOperationTiming(TimedOperation operation, qint64 elapsedMs);
void recordOperationTiming(TimedOperation operation, qint64 elapsedMs, const QString &contextSummary);
void recordOperationTraceSpan(TimedOperation operation, qint64 startUs, qint64 durUs);
qint64 operationTraceNowUs();

class OperationTimer final {
public:
    explicit OperationTimer(TimedOperation operation, QString contextSummary = {})
        : operation_(operation),
          contextSummary_(std::move(contextSummary)),
          startUs_(operationTraceNowUs()) {
        timer_.start();
    }
    ~OperationTimer() {
        const qint64 durUs = qMax(qint64(0), timer_.nsecsElapsed() / 1000);
        recordOperationTiming(operation_, timer_.elapsed(), contextSummary_);
        recordOperationTraceSpan(operation_, startUs_, durUs);
    }

    OperationTimer(const OperationTimer &) = delete;
    OperationTimer &operator=(const OperationTimer &) = delete;

private:
    TimedOperation operation_;
    QString contextSummary_;
    qint64 startUs_ = 0;
    QElapsedTimer timer_;
};

struct OperationTimingEntry {
    QString timestampUtc;
    QString thread;
    QString operation;
    qint64 elapsedMs = 0;
    QString context;
};

struct OperationTimingAggregate {
    QString operation;
    int count = 0;
    qint64 p50Ms = 0;
    qint64 p95Ms = 0;
    qint64 maxMs = 0;
    qint64 totalMs = 0;
};

struct OperationBreadcrumb {
    QString timestampUtc;
    QString thread;
    QString category;
    QString action;
    QString detail;
};

struct OperationLogSnapshot {
    quint64 revision;
    QByteArray text;
};

OperationLogSnapshot operationLogSnapshot(
    quint64 lastSavedRevision = std::numeric_limits<quint64>::max());
void restoreOperationLog(const QByteArray &report);

QVector<OperationTimingEntry> recentOperationTimings(int maxEntries = 256);
QVector<OperationTimingAggregate> aggregateOperationTimings();
void clearOperationTimings();

void recordBreadcrumb(const QString &category, const QString &action, const QString &detail = {});
QVector<OperationBreadcrumb> recentBreadcrumbs(int maxEntries = 64);
void clearBreadcrumbs();

void recordMetadataTraceEvent(const QString &event, const QString &detail);
QStringList recentMetadataTraceEvents(int maxEntries = 64);
void clearMetadataTraceEvents();
} // namespace quesail
