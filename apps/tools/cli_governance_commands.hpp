// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace quesail::cli {

bool isGovernanceCliCommand(const QString &command);

// Runs pii-scan, storage-audit, or subset-extract.
// Exit codes: 0 = pass, 1 = runtime/usage error, 2 = CI gate or FK check failure.
// When stdoutOut/stderrOut are non-null, output is captured there instead of stdout/stderr.
int runGovernanceCliCommand(const QString &command,
                            const QStringList &rawArgs,
                            QByteArray *stdoutOut = nullptr,
                            QByteArray *stderrOut = nullptr);

} // namespace quesail::cli
