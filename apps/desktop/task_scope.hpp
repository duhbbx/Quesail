// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_job.hpp"
#include "quesail/cancellation.hpp"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>

#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

class QThreadPool;

namespace quesail::ui {

enum class TaskLane {
    Metadata,
    QueryAux,
    BackgroundProbe,
};

class TaskScope;

QThreadPool *taskLanePool(TaskLane lane);
bool waitForTaskLaneForTesting(TaskLane lane, int timeoutMs = 5000);

class TaskContext {
public:
    quesail::Cancellation cancel;

    TaskContext(QPointer<TaskScope> scope,
                QString key,
                quint64 seq,
                quesail::Cancellation cancelToken)
        : cancel(std::move(cancelToken)),
          scope_(std::move(scope)),
          key_(std::move(key)),
          seq_(seq) {}

    bool isCancelled() const {
        return !cancel || cancel->load();
    }

    template <typename Fn>
    void postProgress(Fn &&fn) const;

private:
    QPointer<TaskScope> scope_;
    QString key_;
    quint64 seq_ = 0;
};

class TaskScope final : public QObject {
    Q_OBJECT

public:
    explicit TaskScope(QObject *parent = nullptr);
    ~TaskScope() override;

    void cancel(const QString &key);
    void cancelAll();
    bool isRunning(const QString &key) const;
    int activeCount() const;
    bool isCurrent(const QString &key, quint64 seq) const;

    template <typename ResultT, typename WorkFn, typename UiFn, typename ErrorFn>
    void runLatest(const QString &key,
                   TaskLane lane,
                   const char *category,
                   WorkFn &&work,
                   UiFn &&onUi,
                   ErrorFn &&onError) {
        const Slot handle = beginSlot(key);
        QPointer<TaskScope> self(this);
        TaskContext ctx(self, key, handle.seq, handle.cancel);
        const quint64 seq = handle.seq;
        const quesail::Cancellation cancelToken = handle.cancel;
        startGuardedRunnable(
            taskLanePool(lane),
            category,
            [self,
             key,
             seq,
             cancelToken,
             ctx,
             category,
             work = std::forward<WorkFn>(work),
             onUi = std::forward<UiFn>(onUi),
             onError = std::forward<ErrorFn>(onError)]() mutable {
                auto outcome = std::make_shared<std::optional<ResultT>>();
                auto caughtError = std::make_shared<QString>();
                safeRunWorker(
                    category,
                    [&]() {
                        if (ctx.isCancelled())
                            return;
                        outcome->emplace(work(ctx));
                    },
                    [&](const QString &err) {
                        *caughtError = err;
                    });
                postToGui(
                    self,
                    [self,
                     key,
                     seq,
                     cancelToken,
                     outcome,
                     caughtError,
                     onUi = std::move(onUi),
                     onError = std::move(onError)]() mutable {
                        if (!self || !self->finishIfCurrent(key, seq))
                            return;
                        if (cancelToken && cancelToken->load())
                            return;
                        if (!caughtError->isEmpty()) {
                            onError(*caughtError);
                            return;
                        }
                        if (outcome->has_value())
                            onUi(std::move(**outcome));
                    });
            });
    }

    template <typename ResultT, typename WorkFn, typename UiFn>
    void runLatest(const QString &key,
                   TaskLane lane,
                   const char *category,
                   WorkFn &&work,
                   UiFn &&onUi) {
        runLatest<ResultT>(
            key,
            lane,
            category,
            std::forward<WorkFn>(work),
            std::forward<UiFn>(onUi),
            [](const QString &) {});
    }

private:
    struct Slot {
        quint64 seq = 0;
        quesail::Cancellation cancel;
    };

    Slot beginSlot(const QString &key);
    bool finishIfCurrent(const QString &key, quint64 seq);

    QHash<QString, Slot> slots_;
    quint64 nextSeq_ = 0;
};

template <typename Fn>
inline void TaskContext::postProgress(Fn &&fn) const {
    if (isCancelled() || !scope_)
        return;
    const QPointer<TaskScope> guard = scope_;
    const QString keyCopy = key_;
    const quint64 seqCopy = seq_;
    const quesail::Cancellation cancelCopy = cancel;
    postToGui(
        guard,
        [guard, keyCopy, seqCopy, cancelCopy, fn = std::forward<Fn>(fn)]() mutable {
            if (!guard)
                return;
            if (cancelCopy && cancelCopy->load())
                return;
            if (!guard->isCurrent(keyCopy, seqCopy))
                return;
            fn();
        });
}

} // namespace quesail::ui
