// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/worker_migration_hooks.hpp"
#include "quesail/data_transfer.hpp"

#include <QMutex>
#include <QMutexLocker>

namespace quesail {
namespace {

QMutex &hookMutex() {
    static QMutex mutex;
    return mutex;
}

WorkerMigrationRpcHook &hookStorage() {
    static WorkerMigrationRpcHook hook;
    return hook;
}

DataTransferMigrationHooks &transferHookStorage() {
    static DataTransferMigrationHooks hooks;
    return hooks;
}

} // namespace

void registerWorkerMigrationRpcHook(const WorkerMigrationRpcHook &hook) {
    QMutexLocker locker(&hookMutex());
    hookStorage() = hook;
}

WorkerMigrationRpcHook workerMigrationRpcHook() {
    QMutexLocker locker(&hookMutex());
    return hookStorage();
}

void registerDataTransferMigrationHooks(const DataTransferMigrationHooks &hooks) {
    QMutexLocker locker(&hookMutex());
    transferHookStorage() = hooks;
}

DataTransferMigrationHooks dataTransferMigrationHooks() {
    QMutexLocker locker(&hookMutex());
    return transferHookStorage();
}

} // namespace quesail
