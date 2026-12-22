// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/background_tasks.hpp"

namespace quesail {
QVector<TaskInfo> loadPersistedTasks(const QString& dbPath, int limit = 500);
void upsertPersistedTask(const QString& dbPath, const TaskInfo& info, int historyLimit = 500);
void removePersistedTasks(const QString& dbPath, const QStringList& ids);
void clearFinishedPersistedTasks(const QString& dbPath);
} // namespace quesail
