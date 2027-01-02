// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace quesail {

QJsonObject serializeWebWorkbenchProjects(const QString &dataDirectory);

QJsonArray serializeWebWorkbenchConnections(
    const QVector<ConnectionProfile> &profiles,
    const QVector<ConnectionProject> &projects,
    const QString &projectFilter,
    bool forceReadOnly);

} // namespace quesail
