// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <optional>

namespace quesail {

struct WorkerMigrationHelpers {
    DatabaseKind (*parseDriverKind)(const QString &) = nullptr;
    bool (*parseConnectionProfile)(const QJsonObject &,
                                   const QString &,
                                   ConnectionProfile &,
                                   QString *) = nullptr;
    QJsonObject (*makeSuccess)(const QJsonValue &, const QJsonValue &) = nullptr;
    QJsonObject (*makeError)(const QJsonValue &, int, const QString &) = nullptr;
};

struct WorkerMigrationRpcHook {
    bool (*isFastLane)(const QString &method) = nullptr;
    bool (*isQueryLane)(const QString &method) = nullptr;
    std::optional<QJsonObject> (*dispatch)(const QString &method,
                                           const QJsonValue &id,
                                           const QJsonObject &params,
                                           const Cancellation &cancel,
                                           const WorkerMigrationHelpers &helpers) = nullptr;
};

void registerWorkerMigrationRpcHook(const WorkerMigrationRpcHook &hook);
WorkerMigrationRpcHook workerMigrationRpcHook();

} // namespace quesail
