// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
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
    bool gitAvailable = true;
    QString repoRoot;
    QString branch;
    int ahead = 0;
    int behind = 0;
    QVector<GitFileStatus> files;
    QString error;
};

struct GitOperationResult {
    bool ok = false;
    QString stdoutText;
    QString stderrText;
    QString error;
};

struct GitBranchInfo {
    QString name;
    bool isCurrent = false;
    bool isRemote = false;
    QString upstream;
};

struct GitCommitFile {
    QString path;
    QString statusCode;
    QString oldPath;
};

struct GitBlameLine {
    int lineNumber = 0;
    QString commitHash;
    QString shortHash;
    QString author;
    QString dateIso;
    QString summary;
};

struct GitStashEntry {
    QString ref;
    QString branch;
    QString message;
};

struct GitRepoTreeEntry {
    QString relativePath;
    QString absolutePath;
    bool isDir = false;
    bool isSql = false;
    QString statusCode;
    bool staged = false;
    bool unstaged = false;
    bool hasDirtyChild = false;
    int lineCount = -1;
};

struct GitCommitSafetyWarning {
    QString path;
    QString reason;
    qint64 sizeBytes = 0;
};

/// Returns true when a `git` executable is discoverable on the current PATH.
bool isGitExecutableAvailable();

/// Inspects the Git repository containing `directory`, returning branch, ahead/behind counts, and working tree status.
GitWorkspaceSummary inspectGitWorkspace(const QString &directory, const Cancellation &cancel = cancellation(),
                                        int timeoutMs = 15000);

/// Quickly finds the Git repository root enclosing `fileOrDir` (empty string if not inside a repo).
QString findGitRepoRoot(const QString &fileOrDir, const Cancellation &cancel = cancellation());

/// Reads a bounded unified diff (or untracked text preview) for `relativePath` inside `repoRoot`.
QString readGitFileDiff(const QString &repoRoot, const QString &relativePath, bool staged = false,
                        int maxBytes = 524288, const Cancellation &cancel = cancellation());

/// Lists recent Git commits for `repoRoot`, optionally scoped to `relativePath`.
QVector<GitCommitEntry> listGitHistory(const QString &repoRoot, const QString &relativePath = {},
                                       int maxCommits = 50, const Cancellation &cancel = cancellation());

/// Lists history for a single file using `--follow` to track renames.
QVector<GitCommitEntry> listGitFileHistory(const QString &repoRoot, const QString &relativePath,
                                           int maxCommits = 100, const Cancellation &cancel = cancellation());

/// Initializes a new Git repository in `directory`, optionally creating a SQL-friendly `.gitignore`.
GitOperationResult initGitRepository(const QString &directory, bool createSqlGitignore = true,
                                     const Cancellation &cancel = cancellation());

/// Clones `remoteUrl` into `targetDirectory` (rejects option-injection prefixes).
GitOperationResult cloneGitRepository(const QString &remoteUrl, const QString &targetDirectory,
                                      const Cancellation &cancel = cancellation());

GitOperationResult stageGitFiles(const QString &repoRoot, const QStringList &relativePaths,
                                 const Cancellation &cancel = cancellation());

GitOperationResult unstageGitFiles(const QString &repoRoot, const QStringList &relativePaths,
                                   const Cancellation &cancel = cancellation());

/// Applies a unified diff patch to the index (or reverses it when `reverse` is true).
GitOperationResult stageGitHunkPatch(const QString &repoRoot, const QString &unifiedPatch,
                                     bool reverse = false, const Cancellation &cancel = cancellation());

GitOperationResult discardGitFileChanges(const QString &repoRoot, const QStringList &relativePaths,
                                         bool removeUntracked = false, const Cancellation &cancel = cancellation());

GitOperationResult commitGitChanges(const QString &repoRoot, const QString &message,
                                    bool amend = false, const Cancellation &cancel = cancellation());

QVector<GitBranchInfo> listGitBranches(const QString &repoRoot, const Cancellation &cancel = cancellation(),
                                       bool includeRemotes = true);
GitOperationResult checkoutGitBranch(const QString &repoRoot, const QString &branchName,
                                     const Cancellation &cancel = cancellation());
GitOperationResult createGitBranch(const QString &repoRoot, const QString &branchName,
                                   const QString &startPoint = {}, bool checkout = true,
                                   const Cancellation &cancel = cancellation());
GitOperationResult deleteGitBranch(const QString &repoRoot, const QString &branchName,
                                   bool force = false, const Cancellation &cancel = cancellation());

GitOperationResult fetchGitRemote(const QString &repoRoot, const QString &remote = {},
                                  const Cancellation &cancel = cancellation());
GitOperationResult pullGitRemote(const QString &repoRoot, bool rebase = false,
                                 const Cancellation &cancel = cancellation());
GitOperationResult pushGitRemote(const QString &repoRoot, bool setUpstream = false,
                                 const Cancellation &cancel = cancellation());

/// Reads file contents at `revision` (e.g. `HEAD`, commit hash, `:0` for index).
QString readGitFileAtRevision(const QString &repoRoot, const QString &relativePath,
                              const QString &revision = QStringLiteral("HEAD"),
                              int maxBytes = 1048576, const Cancellation &cancel = cancellation(),
                              bool *exists = nullptr);

QVector<GitCommitFile> listGitCommitFiles(const QString &repoRoot, const QString &commitHash,
                                          const Cancellation &cancel = cancellation());
QString readGitCommitFileDiff(const QString &repoRoot, const QString &commitHash,
                              const QString &relativePath, int maxBytes = 524288,
                              const Cancellation &cancel = cancellation());

GitOperationResult restoreGitFileFromRevision(const QString &repoRoot, const QString &relativePath,
                                              const QString &revision, const Cancellation &cancel = cancellation());

QVector<GitBlameLine> readGitFileBlame(const QString &repoRoot, const QString &relativePath,
                                       int maxLines = 10000, const Cancellation &cancel = cancellation());

QVector<GitStashEntry> listGitStashes(const QString &repoRoot, const Cancellation &cancel = cancellation());
GitOperationResult pushGitStash(const QString &repoRoot, const QString &message = {},
                                bool includeUntracked = true, const Cancellation &cancel = cancellation());
GitOperationResult applyOrPopGitStash(const QString &repoRoot, const QString &ref,
                                      bool pop = false, const Cancellation &cancel = cancellation());
GitOperationResult dropGitStash(const QString &repoRoot, const QString &ref,
                                const Cancellation &cancel = cancellation());

/// Counts lines in a text file up to `maxBytes`, returning -1 for missing, oversized, or binary files.
int countScriptFileLinesBounded(const QString &absolutePath, qint64 maxBytes = 2 * 1024 * 1024);

/// Scans `repoRoot` and merges Git status markers onto files and ancestor directories.
QVector<GitRepoTreeEntry> listGitRepositoryFiles(const QString &repoRoot, bool sqlOnly,
                                                 const QVector<GitFileStatus> &statusFiles,
                                                 int maxEntries = 10000,
                                                 const Cancellation &cancel = cancellation(),
                                                 bool computeLineCounts = true);

/// Flags oversized or potentially sensitive files before commit.
QVector<GitCommitSafetyWarning> checkGitCommitSafety(const QString &repoRoot,
                                                     const QStringList &stagedPaths,
                                                     qint64 maxFileBytes = 5 * 1024 * 1024);

GitOperationResult appendGitignorePattern(const QString &repoRoot, const QString &pattern);

} // namespace quesail
