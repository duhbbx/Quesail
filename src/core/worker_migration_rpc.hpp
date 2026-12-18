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

bool isMigrationFastLaneMethod(const QString &method);
bool isMigrationQueryLaneMethod(const QString &method);

std::optional<QJsonObject> dispatchMigrationWorkerRpc(const QString &method,
                                                      const QJsonValue &id,
                                                      const QJsonObject &params,
                                                      const Cancellation &cancel,
                                                      const WorkerMigrationHelpers &helpers);

} // namespace quesail
