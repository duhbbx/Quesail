// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "task_scope.hpp"

#include "quesail/sql/compiler/worker_stack.hpp"

#include <QCoreApplication>
#include <QThreadPool>

namespace quesail::ui {

namespace {

QThreadPool *makeLanePool(int maxThreads) {
    QCoreApplication *app = QCoreApplication::instance();
    auto *pool = new QThreadPool(app);
    pool->setMaxThreadCount(maxThreads);
    pool->setExpiryTimeout(30000);
    pool->setStackSize(quesail::sql::compiler::workerStackBytes);
    if (app) {
        QObject::connect(app, &QCoreApplication::aboutToQuit, pool, [pool] {
            pool->waitForDone();
        });
    }
    return pool;
}

} // namespace

QThreadPool *taskLanePool(TaskLane lane) {
    switch (lane) {
    case TaskLane::Metadata: {
        static QPointer<QThreadPool> pool;
        if (!pool)
            pool = makeLanePool(2);
        return pool.data();
    }
    case TaskLane::QueryAux: {
        static QPointer<QThreadPool> pool;
        if (!pool)
            pool = makeLanePool(4);
        return pool.data();
    }
    case TaskLane::BackgroundProbe: {
        static QPointer<QThreadPool> pool;
        if (!pool)
            pool = makeLanePool(2);
        return pool.data();
    }
    }
    return QThreadPool::globalInstance();
}

bool waitForTaskLaneForTesting(TaskLane lane, int timeoutMs) {
    QThreadPool *pool = taskLanePool(lane);
    return pool ? pool->waitForDone(timeoutMs) : true;
}

TaskScope::TaskScope(QObject *parent)
    : QObject(parent) {}

TaskScope::~TaskScope() {
    cancelAll();
}

void TaskScope::cancel(const QString &key) {
    const auto it = slots_.find(key);
    if (it == slots_.end())
        return;
    if (it->cancel)
        it->cancel->store(true);
    slots_.erase(it);
}

void TaskScope::cancelAll() {
    for (auto it = slots_.begin(); it != slots_.end(); ++it) {
        if (it->cancel)
            it->cancel->store(true);
    }
    slots_.clear();
}

bool TaskScope::isRunning(const QString &key) const {
    return slots_.contains(key);
}

int TaskScope::activeCount() const {
    return int(slots_.size());
}

bool TaskScope::isCurrent(const QString &key, quint64 seq) const {
    const auto it = slots_.constFind(key);
    return it != slots_.constEnd() && it->seq == seq;
}

TaskScope::Slot TaskScope::beginSlot(const QString &key) {
    cancel(key);
    Slot slot;
    slot.seq = ++nextSeq_;
    slot.cancel = quesail::cancellation();
    slots_.insert(key, slot);
    return slot;
}

bool TaskScope::finishIfCurrent(const QString &key, quint64 seq) {
    const auto it = slots_.find(key);
    if (it == slots_.end() || it->seq != seq)
        return false;
    slots_.erase(it);
    return true;
}

} // namespace quesail::ui
