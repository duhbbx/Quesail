#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/worker_migration_hooks.hpp"

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <optional>

namespace quesail {

bool isMigrationFastLaneMethod(const QString &method);
bool isMigrationQueryLaneMethod(const QString &method);

std::optional<QJsonObject> dispatchMigrationWorkerRpc(const QString &method,
                                                      const QJsonValue &id,
                                                      const QJsonObject &params,
                                                      const Cancellation &cancel,
                                                      const WorkerMigrationHelpers &helpers);

} // namespace quesail
