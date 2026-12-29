// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace quesail::cli {

bool isCiCommand(const QString &command);

// Runs lint, profile, schema-diff, or migration-preflight.
// Exit codes: 0 = pass, 1 = runtime/usage error, 2 = CI gate failure.
// When stdoutOut/stderrOut are non-null, output is captured there instead of stdout/stderr.
int runCiCommand(const QString &command,
                 const QStringList &rawArgs,
                 QByteArray *stdoutOut = nullptr,
                 QByteArray *stderrOut = nullptr);

} // namespace quesail::cli
