// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"
#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QThreadPool>
#include <QVariant>
#include <functional>

namespace quesail {

enum class TaskState { Queued, Running, Cancelling, Succeeded, Failed, Cancelled };
enum class TaskUnit { Items, Rows, Bytes, Pages, Tables, Statements, Files };

struct TaskProgress {
    qint64 done = 0;
    qint64 total = 0; // Zero means unknown.
    TaskUnit unit = TaskUnit::Items;
    QString phase;
    int stageIndex = 0;       // 1-based stage index for multi-stage tasks (0 = unused).
    int stageCount = 0;       // Total stages (>1 enables multi-stage display).
    qint64 secondaryDone = 0; // Optional secondary counter (e.g. bytes written alongside rows).
    TaskUnit secondaryUnit = TaskUnit::Bytes;
    int percentOverride = -1; // 0..100 explicit percentage override (-1 = auto).
};

using TaskProgressCallback = std::function<void(const TaskProgress&)>;

struct TaskContext {
    Cancellation cancel;
    TaskProgressCallback report; // Valid on the worker thread until Work returns.
};

struct TaskSpec {
    QString title;
    QString scope;
    QString resource; // Tasks using the same resource run consecutively.
    QString output;   // Optional file reserved during execution.
    bool silentSuccess = false;
    QString originKind;
    QString originPayloadJson;
};

struct TaskResult {
    QString detail;
    QString error;
    QString failedSqlExport;
    QStringList artifacts;
    bool cancelled = false;
    QVariant payload;
    QString originPayloadJson;
};

struct TaskInfo {
    QString id;
    TaskSpec spec;
    TaskState state = TaskState::Queued;
    TaskProgress progress;
    QString detail, error, failedSqlExport;
    QStringList artifacts;
    QDateTime submittedAt, finishedAt;
    bool active() const {
        return state == TaskState::Queued || state == TaskState::Running || state == TaskState::Cancelling;
    }
};

QString formatElapsedDuration(qint64 elapsedMs, bool liveTick = false);

class BackgroundTasks final : public QObject {
    Q_OBJECT
public:
    using Work = std::function<TaskResult(const TaskContext&)>;
    explicit BackgroundTasks(QObject* parent = nullptr, const QString& storePath = {});
    ~BackgroundTasks() override;

    // Called on the owner's thread. Work must use independent driver sessions
    // and capture value snapshots, never widgets or live query sessions.
    QString submit(TaskSpec, Work, QString* rejection = nullptr);
    bool cancel(const QString& id);
    const TaskInfo* info(const QString& id) const;
    QVector<TaskInfo> history() const;
    int activeCount() const;
    bool removeTask(const QString& id);
    int removeTasks(const QStringList& ids);
    void clearFinished();
    QString trackExternal(TaskSpec spec, Cancellation cancelToken = {});
    void updateExternalProgress(const QString& id, const TaskProgress& progress);
    void finishExternal(const QString& id, TaskResult result);

signals:
    void changed(const QString& id);
    void finished(const QString& id, const quesail::TaskResult& result);

private:
    struct Entry {
        TaskInfo info;
        Work work;
        Cancellation token;
        QString outputKey;
        bool external = false;
    };
    QThreadPool pool_;
    QString storePath_;
    QHash<QString, Entry> entries_;
    QStringList order_;
    int running_ = 0;
    bool scheduling_ = false;

    void schedule();
    void complete(const QString&, TaskResult);
    void trimHistory();
};

QString backgroundTaskStorePath(const QString& directory);

struct RunawayTaskAlert {
    QString taskId;
    QString title;
    qint64 elapsedMs = 0;
    bool stuckCancelling = false;
};
QVector<RunawayTaskAlert> detectRunawayBackgroundTasks(const QVector<TaskInfo>& tasks,
                                                       const QDateTime& nowUtc,
                                                       qint64 runningThresholdMs = 300000,
                                                       qint64 cancellingGraceMs = 15000);
bool shouldReuseOpenCursorForNextPage(bool cursorOpen,
                                      bool queryTextUnchanged,
                                      bool connectionHealthy,
                                      qint64 fetchedRowsSoFar,
                                      qint64 maxCursorRows = 500000);
bool shouldShowErrorDialogMessage(const QString& errorText);
bool shouldClearLoadingSpinnerAfterTimeout(bool isLoading,
                                           bool timedOut,
                                           bool cancelled,
                                           bool finished);
struct WatchdogTimeoutDecision {
    bool timedOut = false;
    bool shouldAutoCancel = false;
    QString message;
};
WatchdogTimeoutDecision evaluateOperationWatchdogTimeout(const QString& operationKind,
                                                         qint64 elapsedSeconds,
                                                         qint64 limitSeconds);

}
