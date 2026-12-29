// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>

namespace quesail::sqlite_worker {
QByteArray pythonStdioV1Script();
QByteArray buildRemoteLaunchCommand(const QString &legacyProductName);
}
