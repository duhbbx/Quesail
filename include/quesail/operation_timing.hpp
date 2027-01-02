// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>
#include <QStringList>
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
    DisplaySqlFile
};

inline constexpr qint64 operationLogThresholdMs = 100;
inline constexpr int operationLogMaxEntries = 512;
inline constexpr int operationLogMaxFileBytes = 128 * 1024;

void recordOperationTiming(TimedOperation operation, qint64 elapsedMs);
void recordOperationTraceSpan(TimedOperation operation, qint64 startUs, qint64 durUs);
qint64 operationTraceNowUs();

class OperationTimer final {
public:
    explicit OperationTimer(TimedOperation operation)
        : operation_(operation), startUs_(operationTraceNowUs()) {
        timer_.start();
    }
    ~OperationTimer() {
        const qint64 durUs = qMax<qint64>(0, timer_.nsecsElapsed() / 1000);
        recordOperationTiming(operation_, timer_.elapsed());
        recordOperationTraceSpan(operation_, startUs_, durUs);
    }

    OperationTimer(const OperationTimer&) = delete;
    OperationTimer& operator=(const OperationTimer&) = delete;

private:
    TimedOperation operation_;
    qint64 startUs_ = 0;
    QElapsedTimer timer_;
};

struct OperationLogSnapshot {
    quint64 revision;
    QByteArray text;
};

OperationLogSnapshot operationLogSnapshot(
    quint64 lastSavedRevision = std::numeric_limits<quint64>::max());
void restoreOperationLog(const QByteArray& report);

void recordMetadataTraceEvent(const QString& event, const QString& detail);
QStringList recentMetadataTraceEvents(int maxEntries = 64);
void clearMetadataTraceEvents();
}
