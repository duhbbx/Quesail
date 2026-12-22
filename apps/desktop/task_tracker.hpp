// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "task_center.hpp"
#include "quesail/background_tasks.hpp"

#include <QElapsedTimer>
#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <atomic>
#include <memory>

namespace quesail::ui {

class TrackedExternalTask final {
public:
    TrackedExternalTask(QWidget* owner, quesail::TaskSpec spec, quesail::Cancellation cancel = {})
        : manager_(backgroundTasksFor(owner)), cancel_(std::move(cancel)) {
        if (manager_) {
            id_ = manager_->trackExternal(std::move(spec), cancel_);
            if (!id_.isEmpty() && owner)
                rememberTaskOrigin(id_, owner, true);
        }
        timer_.start();
    }

    ~TrackedExternalTask() {
        if (!finished_.load()) {
            quesail::TaskResult result;
            result.cancelled = true;
            finish(std::move(result));
        }
    }

    QString id() const { return id_; }
    bool active() const { return manager_ && !id_.isEmpty() && !finished_.load(); }

    void reportProgress(const quesail::TaskProgress& progress) {
        if (!active()) return;
        const bool force = progress.total > 0 && progress.done >= progress.total;
        if (!force && timer_.isValid() && timer_.elapsed() < 200)
            return;
        timer_.restart();
        QPointer<quesail::BackgroundTasks> mgr = manager_;
        const QString taskId = id_;
        if (!mgr) return;
        QMetaObject::invokeMethod(mgr.data(), [mgr, taskId, progress] {
            if (mgr) mgr->updateExternalProgress(taskId, progress);
        }, Qt::QueuedConnection);
    }

    void finish(quesail::TaskResult result) {
        if (finished_.exchange(true)) return;
        QPointer<quesail::BackgroundTasks> mgr = manager_;
        const QString taskId = id_;
        if (!mgr || taskId.isEmpty()) return;
        if (QThread::currentThread() == mgr->thread()) {
            mgr->finishExternal(taskId, std::move(result));
        } else {
            QMetaObject::invokeMethod(mgr.data(), [mgr, taskId, result = std::move(result)]() mutable {
                if (mgr) mgr->finishExternal(taskId, std::move(result));
            }, Qt::QueuedConnection);
        }
    }

private:
    QPointer<quesail::BackgroundTasks> manager_;
    QString id_;
    quesail::Cancellation cancel_;
    QElapsedTimer timer_;
    std::atomic_bool finished_{false};
};

inline std::shared_ptr<TrackedExternalTask> trackBackgroundTask(QWidget* owner,
                                                                quesail::TaskSpec spec,
                                                                quesail::Cancellation cancel = {}) {
    return std::make_shared<TrackedExternalTask>(owner, std::move(spec), std::move(cancel));
}

} // namespace quesail::ui
