// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

struct GitFileStatus {
    QString path;
    QString statusCode;
    bool staged = false;
    bool unstaged = false;
    bool isSql = false;
};

struct GitCommitEntry {
    QString hash;
    QString shortHash;
    QString author;
    QString dateIso;
    QString subject;
};

struct GitWorkspaceSummary {
    bool isGitRepo = false;
    QString repoRoot;
    QString branch;
    int ahead = 0;
    int behind = 0;
    QVector<GitFileStatus> files;
    QString error;
};

/// Inspects the Git repository containing `directory`, returning branch, ahead/behind counts, and working tree status.
GitWorkspaceSummary inspectGitWorkspace(const QString &directory, const Cancellation &cancel = cancellation());

/// Reads a bounded unified diff (or untracked text preview) for `relativePath` inside `repoRoot`.
QString readGitFileDiff(const QString &repoRoot, const QString &relativePath, bool staged = false,
                        int maxBytes = 524288, const Cancellation &cancel = cancellation());

/// Lists recent Git commits for `repoRoot`, optionally scoped to `relativePath`.
QVector<GitCommitEntry> listGitHistory(const QString &repoRoot, const QString &relativePath = {},
                                       int maxCommits = 50, const Cancellation &cancel = cancellation());

} // namespace quesail
