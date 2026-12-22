// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QJsonValue>
#include <functional>

namespace quesail {

struct WorkerTableChildBatchHelpers {
    std::function<bool(const QJsonObject &, const QString &, ConnectionProfile &, QString *)> parseProfile;
    std::function<QJsonObject(const QJsonValue &, const QJsonObject &)> makeSuccess;
    std::function<QJsonObject(const QJsonValue &, int, const QString &)> makeError;
};

QJsonObject handleWorkerTableChildBatch(const QJsonValue &id,
                                        const QJsonObject &params,
                                        const Cancellation &cancel,
                                        const WorkerTableChildBatchHelpers &helpers);

} // namespace quesail
