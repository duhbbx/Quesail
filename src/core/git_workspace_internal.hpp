// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace quesail::git_internal {

constexpr int kDefaultGitTimeoutMs = 15000;
constexpr int kLongGitTimeoutMs = 120000;
constexpr int kMaxStderrBytes = 64 * 1024;

struct GitCommandResult {
    bool normalExit = false;
    bool failedToStart = false;
    bool cancelled = false;
    bool truncated = false;
    int exitCode = -1;
    QByteArray stdoutData;
    QByteArray stderrData;
    QString error;
};

bool isCancelled(const Cancellation &cancel);
bool isSqlFileExtension(const QString &path);
bool isSafePathInsideRoot(const QString &repoRoot, const QString &relativePath, QString *resolvedPath = nullptr);
QString resolvedGitExecutable();

GitCommandResult runGitCommand(const QString &workingDir,
                               const QStringList &args,
                               const Cancellation &cancel = cancellation(),
                               qsizetype maxStdoutBytes = 4 * 1024 * 1024,
                               int timeoutMs = kDefaultGitTimeoutMs,
                               const QByteArray &stdinData = {});

} // namespace quesail::git_internal
