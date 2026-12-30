// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/git_workspace.hpp"
#include "git_workspace_internal.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <algorithm>
#include <cstring>

namespace quesail {
namespace {

using git_internal::GitCommandResult;
using git_internal::isCancelled;
using git_internal::isSafePathInsideRoot;
using git_internal::isSqlFileExtension;
using git_internal::kLongGitTimeoutMs;
using git_internal::runGitCommand;

GitOperationResult toOpResult(const GitCommandResult &res, const QString &fallbackError = {}) {
    GitOperationResult out;
    out.stdoutText = QString::fromUtf8(res.stdoutData).trimmed();
    out.stderrText = QString::fromUtf8(res.stderrData).trimmed();
    out.ok = res.normalExit && !res.failedToStart && !res.cancelled && res.exitCode == 0;
    if (!out.ok) {
        if (!res.error.isEmpty())
            out.error = res.error;
        else if (!out.stderrText.isEmpty())
            out.error = out.stderrText;
        else if (!out.stdoutText.isEmpty())
            out.error = out.stdoutText;
        else
            out.error = fallbackError.isEmpty() ? QStringLiteral("Git 命令执行失败") : fallbackError;
    }
    return out;
}

bool validRefToken(const QString &name) {
    const QString t = name.trimmed();
    return !t.isEmpty() && !t.startsWith(QLatin1Char('-')) && !t.contains(QLatin1Char('\0')) &&
           !t.contains(QLatin1Char('\n')) && !t.contains(QLatin1Char('\r'));
}

QString normalizeRelPath(const QString &path) {
    return QDir::fromNativeSeparators(path.trimmed());
}

} // namespace

QString findGitRepoRoot(const QString &fileOrDir, const Cancellation &cancel) {
    if (isCancelled(cancel))
        return {};
    const QString trimmed = fileOrDir.trimmed();
    if (trimmed.isEmpty())
        return {};
    QFileInfo info(trimmed);
    const QString startDir = info.isDir() ? info.absoluteFilePath() : info.absolutePath();
    if (startDir.isEmpty())
        return {};

    // Fast path: direct .git/ directory with HEAD avoids spawning git rev-parse.
    const QDir directDir(startDir);
    const QFileInfo directDotGit(directDir.filePath(QStringLiteral(".git")));
    if (directDotGit.exists() && directDotGit.isDir() &&
        QFileInfo::exists(directDir.filePath(QStringLiteral(".git/HEAD")))) {
        const QString canon = QFileInfo(startDir).canonicalFilePath();
        return QDir::cleanPath(canon.isEmpty() ? startDir : canon);
    }

    // Fast upward walk to avoid spawning git for files outside any repo.
    QDir dir(startDir);
    bool foundMarker = false;
    for (int depth = 0; depth < 64; ++depth) {
        if (dir.exists(QStringLiteral(".git"))) {
            foundMarker = true;
            break;
        }
        if (!dir.cdUp())
            break;
    }
    if (!foundMarker)
        return {};

    const auto res = runGitCommand(startDir, {QStringLiteral("rev-parse"), QStringLiteral("--show-toplevel")},
                                   cancel, 65536, 5000);
    if (!res.normalExit || res.exitCode != 0)
        return {};
    return QDir::cleanPath(QString::fromUtf8(res.stdoutData).trimmed());
}

QVector<GitCommitEntry> listGitFileHistory(const QString &repoRoot, const QString &relativePath,
                                           int maxCommits, const Cancellation &cancel) {
    QVector<GitCommitEntry> entries;
    if (isCancelled(cancel) || repoRoot.trimmed().isEmpty() || relativePath.trimmed().isEmpty())
        return entries;
    const int bounded = qBound(1, maxCommits, 500);
    const QStringList args{
        QStringLiteral("log"),
        QStringLiteral("--follow"),
        QStringLiteral("--max-count=%1").arg(bounded),
        QStringLiteral("--date=iso-strict"),
        QStringLiteral("--format=%H%x1f%h%x1f%an%x1f%aI%x1f%s%x1e"),
        QStringLiteral("--"),
        normalizeRelPath(relativePath),
    };
    const auto res = runGitCommand(repoRoot, args, cancel, 2 * 1024 * 1024);
    if (res.cancelled || res.failedToStart || !res.normalExit || res.exitCode != 0)
        return entries;
    const QList<QByteArray> records = res.stdoutData.split('\x1e');
    for (const QByteArray &raw : records) {
        if (isCancelled(cancel))
            break;
        const QByteArray trimmed = raw.trimmed();
        if (trimmed.isEmpty())
            continue;
        const QList<QByteArray> fields = trimmed.split('\x1f');
        if (int(fields.size()) < 5)
            continue;
        GitCommitEntry e;
        e.hash = QString::fromUtf8(fields.at(0)).trimmed();
        e.shortHash = QString::fromUtf8(fields.at(1)).trimmed();
        e.author = QString::fromUtf8(fields.at(2)).trimmed();
        e.dateIso = QString::fromUtf8(fields.at(3)).trimmed();
        e.subject = QString::fromUtf8(fields.at(4)).trimmed();
        if (!e.hash.isEmpty())
            entries.append(e);
    }
    return entries;
}

GitOperationResult initGitRepository(const QString &directory, bool createSqlGitignore,
                                     const Cancellation &cancel) {
    GitOperationResult out;
    const QString trimmed = directory.trimmed();
    if (trimmed.isEmpty()) {
        out.error = QStringLiteral("请选择要初始化的目录");
        return out;
    }
    QDir dir(trimmed);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        out.error = QStringLiteral("无法创建目标目录");
        return out;
    }
    out = toOpResult(runGitCommand(dir.absolutePath(), {QStringLiteral("init")}, cancel),
                     QStringLiteral("初始化 Git 仓库失败"));
    if (out.ok && createSqlGitignore) {
        const QString ignorePath = dir.filePath(QStringLiteral(".gitignore"));
        if (!QFileInfo::exists(ignorePath)) {
            QFile f(ignorePath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                f.write(
                    "# Quesail SQL repository defaults\n"
                    ".DS_Store\n"
                    "Thumbs.db\n"
                    "*.tmp\n"
                    "*.bak\n"
                    "*.dmp\n"
                    "*.csv\n"
                    ".env\n"
                    ".env.*\n"
                    "*.key\n"
                    "*.pem\n"
                    "*.p12\n"
                    "*.pfx\n"
                    "id_rsa*\n");
                f.close();
            }
        }
    }
    return out;
}

GitOperationResult cloneGitRepository(const QString &remoteUrl, const QString &targetDirectory,
                                      const Cancellation &cancel) {
    GitOperationResult out;
    const QString url = remoteUrl.trimmed();
    const QString target = targetDirectory.trimmed();
    if (url.isEmpty() || url.startsWith(QLatin1Char('-'))) {
        out.error = QStringLiteral("请输入有效的 Git 仓库地址");
        return out;
    }
    if (target.isEmpty() || target.startsWith(QLatin1Char('-'))) {
        out.error = QStringLiteral("请选择有效的本地目标目录");
        return out;
    }
    QFileInfo targetInfo(target);
    const QString parentDir = targetInfo.absolutePath();
    QDir parent(parentDir);
    if (!parent.exists() && !parent.mkpath(QStringLiteral("."))) {
        out.error = QStringLiteral("无法创建克隆父目录");
        return out;
    }
    const QStringList args{QStringLiteral("clone"), QStringLiteral("--"), url, targetInfo.absoluteFilePath()};
    return toOpResult(runGitCommand(parent.absolutePath(), args, cancel, 2 * 1024 * 1024, kLongGitTimeoutMs),
                      QStringLiteral("克隆 Git 仓库失败"));
}

GitOperationResult stageGitFiles(const QString &repoRoot, const QStringList &relativePaths,
                                 const Cancellation &cancel) {
    GitOperationResult out;
    if (relativePaths.isEmpty()) {
        out.ok = true;
        return out;
    }
    QStringList args{QStringLiteral("add"), QStringLiteral("--")};
    for (const QString &p : relativePaths) {
        const QString clean = normalizeRelPath(p);
        if (!clean.isEmpty())
            args << clean;
    }
    if (int(args.size()) <= 2) {
        out.ok = true;
        return out;
    }
    return toOpResult(runGitCommand(repoRoot, args, cancel), QStringLiteral("暂存文件失败"));
}

GitOperationResult unstageGitFiles(const QString &repoRoot, const QStringList &relativePaths,
                                   const Cancellation &cancel) {
    GitOperationResult out;
    if (relativePaths.isEmpty()) {
        out.ok = true;
        return out;
    }
    QStringList cleaned;
    for (const QString &p : relativePaths) {
        const QString clean = normalizeRelPath(p);
        if (!clean.isEmpty())
            cleaned << clean;
    }
    if (cleaned.isEmpty()) {
        out.ok = true;
        return out;
    }
    const auto headCheck = runGitCommand(repoRoot, {QStringLiteral("rev-parse"), QStringLiteral("--verify"), QStringLiteral("HEAD")},
                                         cancel, 4096, 5000);
    const bool hasHead = headCheck.normalExit && headCheck.exitCode == 0;
    QStringList args;
    if (hasHead)
        args = QStringList{QStringLiteral("reset"), QStringLiteral("HEAD"), QStringLiteral("--")};
    else
        args = QStringList{QStringLiteral("rm"), QStringLiteral("--cached"), QStringLiteral("--")};
    args.append(cleaned);
    return toOpResult(runGitCommand(repoRoot, args, cancel), QStringLiteral("取消暂存失败"));
}

GitOperationResult stageGitHunkPatch(const QString &repoRoot, const QString &unifiedPatch,
                                     bool reverse, const Cancellation &cancel) {
    GitOperationResult out;
    if (unifiedPatch.trimmed().isEmpty()) {
        out.error = QStringLiteral("变更块补丁为空");
        return out;
    }
    QStringList args{QStringLiteral("apply"), QStringLiteral("--cached"), QStringLiteral("--unidiff-zero")};
    if (reverse)
        args << QStringLiteral("--reverse");
    args << QStringLiteral("-");
    return toOpResult(runGitCommand(repoRoot, args, cancel, 512 * 1024, 15000, unifiedPatch.toUtf8()),
                      reverse ? QStringLiteral("取消暂存当前块失败") : QStringLiteral("暂存当前块失败"));
}

GitOperationResult discardGitFileChanges(const QString &repoRoot, const QStringList &relativePaths,
                                         bool removeUntracked, const Cancellation &cancel) {
    GitOperationResult out;
    if (relativePaths.isEmpty()) {
        out.ok = true;
        return out;
    }
    const auto status = inspectGitWorkspace(repoRoot, cancel);
    QSet<QString> untracked;
    for (const auto &f : status.files) {
        if (f.statusCode == QLatin1String("??"))
            untracked.insert(normalizeRelPath(f.path));
    }

    QStringList trackedPaths;
    QStringList toRemove;
    for (const QString &p : relativePaths) {
        const QString clean = normalizeRelPath(p);
        if (clean.isEmpty())
            continue;
        if (untracked.contains(clean))
            toRemove << clean;
        else
            trackedPaths << clean;
    }

    if (!trackedPaths.isEmpty()) {
        QStringList args{QStringLiteral("checkout"), QStringLiteral("--")};
        args.append(trackedPaths);
        out = toOpResult(runGitCommand(repoRoot, args, cancel), QStringLiteral("放弃更改失败"));
        if (!out.ok)
            return out;
    }

    if (removeUntracked && !toRemove.isEmpty()) {
        for (const QString &rel : toRemove) {
            QString resolved;
            if (!isSafePathInsideRoot(repoRoot, rel, &resolved)) {
                out.ok = false;
                out.error = quesail::trText(QStringLiteral("拒绝删除仓库外路径：%1")).arg(rel);
                return out;
            }
            QFileInfo info(resolved);
            if (info.isFile() || info.isSymLink()) {
                if (!QFile::remove(resolved)) {
                    out.ok = false;
                    out.error = quesail::trText(QStringLiteral("无法删除未跟踪文件：%1")).arg(rel);
                    return out;
                }
            }
        }
    }

    out.ok = true;
    return out;
}

GitOperationResult commitGitChanges(const QString &repoRoot, const QString &message,
                                    bool amend, const Cancellation &cancel) {
    GitOperationResult out;
    const QString trimmed = message.trimmed();
    if (!amend && trimmed.isEmpty()) {
        out.error = QStringLiteral("请输入提交说明");
        return out;
    }
    QStringList args{QStringLiteral("commit")};
    if (amend)
        args << QStringLiteral("--amend");
    if (!trimmed.isEmpty())
        args << QStringLiteral("-m") << trimmed;
    else
        args << QStringLiteral("--no-edit");
    return toOpResult(runGitCommand(repoRoot, args, cancel), QStringLiteral("Git 提交失败"));
}

QVector<GitBranchInfo> listGitBranches(const QString &repoRoot, const Cancellation &cancel, bool includeRemotes) {
    QVector<GitBranchInfo> result;
    if (isCancelled(cancel) || repoRoot.trimmed().isEmpty())
        return result;
    QStringList args{
        QStringLiteral("--no-optional-locks"),
        QStringLiteral("for-each-ref"),
        QStringLiteral("--format=%(HEAD)%09%(refname:short)%09%(upstream:short)%09%(refname)"),
        QStringLiteral("refs/heads"),
    };
    if (includeRemotes)
        args.append(QStringLiteral("refs/remotes"));
    const auto res = runGitCommand(repoRoot, args, cancel, 512 * 1024, 5000);
    if (!res.normalExit || res.exitCode != 0)
        return result;
    const QStringList lines = QString::fromUtf8(res.stdoutData).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &rawLine : lines) {
        const QStringList fields = rawLine.split(QLatin1Char('\t'));
        if (int(fields.size()) < 4)
            continue;
        const QString fullRef = fields.at(3).trimmed();
        if (fullRef.endsWith(QLatin1String("/HEAD")))
            continue;
        GitBranchInfo b;
        b.isCurrent = fields.at(0).trimmed() == QLatin1String("*");
        b.name = fields.at(1).trimmed();
        b.upstream = fields.at(2).trimmed();
        b.isRemote = fullRef.startsWith(QLatin1String("refs/remotes/"));
        if (!b.name.isEmpty())
            result.append(b);
    }
    return result;
}

GitOperationResult checkoutGitBranch(const QString &repoRoot, const QString &branchName,
                                     const Cancellation &cancel) {
    if (!validRefToken(branchName)) {
        GitOperationResult out;
        out.error = QStringLiteral("无效的分支名称");
        return out;
    }
    return toOpResult(runGitCommand(repoRoot, {QStringLiteral("checkout"), branchName.trimmed()}, cancel),
                      QStringLiteral("切换分支失败"));
}

GitOperationResult createGitBranch(const QString &repoRoot, const QString &branchName,
                                   const QString &startPoint, bool checkout,
                                   const Cancellation &cancel) {
    if (!validRefToken(branchName)) {
        GitOperationResult out;
        out.error = QStringLiteral("无效的分支名称");
        return out;
    }
    QStringList args;
    if (checkout)
        args = QStringList{QStringLiteral("checkout"), QStringLiteral("-b"), branchName.trimmed()};
    else
        args = QStringList{QStringLiteral("branch"), branchName.trimmed()};
    if (!startPoint.trimmed().isEmpty()) {
        if (!validRefToken(startPoint)) {
            GitOperationResult out;
            out.error = QStringLiteral("无效的起始提交或分支");
            return out;
        }
        args << startPoint.trimmed();
    }
    return toOpResult(runGitCommand(repoRoot, args, cancel), QStringLiteral("创建分支失败"));
}

GitOperationResult deleteGitBranch(const QString &repoRoot, const QString &branchName,
                                   bool force, const Cancellation &cancel) {
    if (!validRefToken(branchName)) {
        GitOperationResult out;
        out.error = QStringLiteral("无效的分支名称");
        return out;
    }
    return toOpResult(
        runGitCommand(repoRoot,
                      {QStringLiteral("branch"), force ? QStringLiteral("-D") : QStringLiteral("-d"), branchName.trimmed()},
                      cancel),
        QStringLiteral("删除分支失败"));
}

GitOperationResult fetchGitRemote(const QString &repoRoot, const QString &remote,
                                  const Cancellation &cancel) {
    QStringList args{QStringLiteral("fetch")};
    if (!remote.trimmed().isEmpty()) {
        if (!validRefToken(remote)) {
            GitOperationResult out;
            out.error = QStringLiteral("无效的远程仓库名称");
            return out;
        }
        args << remote.trimmed();
    } else {
        args << QStringLiteral("--all") << QStringLiteral("--prune");
    }
    return toOpResult(runGitCommand(repoRoot, args, cancel, 1024 * 1024, kLongGitTimeoutMs),
                      QStringLiteral("拉取远程更新失败"));
}

GitOperationResult pullGitRemote(const QString &repoRoot, bool rebase, const Cancellation &cancel) {
    QStringList args{QStringLiteral("pull")};
    if (rebase)
        args << QStringLiteral("--rebase");
    return toOpResult(runGitCommand(repoRoot, args, cancel, 1024 * 1024, kLongGitTimeoutMs),
                      QStringLiteral("拉取失败"));
}

GitOperationResult pushGitRemote(const QString &repoRoot, bool setUpstream, const Cancellation &cancel) {
    QStringList args{QStringLiteral("push")};
    if (setUpstream) {
        const auto br = runGitCommand(repoRoot, {QStringLiteral("rev-parse"), QStringLiteral("--abbrev-ref"), QStringLiteral("HEAD")},
                                      cancel, 4096, 5000);
        const QString name = QString::fromUtf8(br.stdoutData).trimmed();
        if (!name.isEmpty() && name != QLatin1String("HEAD"))
            args << QStringLiteral("-u") << QStringLiteral("origin") << name;
    }
    return toOpResult(runGitCommand(repoRoot, args, cancel, 1024 * 1024, kLongGitTimeoutMs),
                      QStringLiteral("推送失败"));
}

QString readGitFileAtRevision(const QString &repoRoot, const QString &relativePath,
                              const QString &revision, int maxBytes,
                              const Cancellation &cancel, bool *exists) {
    if (exists)
        *exists = false;
    if (isCancelled(cancel) || repoRoot.trimmed().isEmpty() || relativePath.trimmed().isEmpty())
        return {};
    const QString rev = revision.trimmed().isEmpty() ? QStringLiteral("HEAD") : revision.trimmed();
    const QString spec = rev + QLatin1Char(':') + normalizeRelPath(relativePath);
    const int bounded = qBound(1024, maxBytes, 8 * 1024 * 1024);
    const auto res = runGitCommand(repoRoot, {QStringLiteral("show"), spec}, cancel, bounded);
    if (!res.normalExit || res.exitCode != 0)
        return {};
    if (exists)
        *exists = true;
    return QString::fromUtf8(res.stdoutData);
}

QVector<GitCommitFile> listGitCommitFiles(const QString &repoRoot, const QString &commitHash,
                                          const Cancellation &cancel) {
    QVector<GitCommitFile> out;
    if (!validRefToken(commitHash) || isCancelled(cancel))
        return out;
    const auto res = runGitCommand(
        repoRoot,
        {QStringLiteral("diff-tree"), QStringLiteral("--no-commit-id"), QStringLiteral("--name-status"),
         QStringLiteral("-r"), QStringLiteral("--root"), commitHash.trimmed()},
        cancel, 1024 * 1024);
    if (!res.normalExit || res.exitCode != 0)
        return out;
    const QString text = QString::fromUtf8(res.stdoutData);
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const QStringList cols = line.split(QLatin1Char('\t'));
        if (int(cols.size()) < 2)
            continue;
        GitCommitFile f;
        f.statusCode = cols.at(0).trimmed();
        if (int(cols.size()) >= 3 && (f.statusCode.startsWith(QLatin1Char('R')) || f.statusCode.startsWith(QLatin1Char('C')))) {
            f.oldPath = cols.at(1).trimmed();
            f.path = cols.at(2).trimmed();
        } else {
            f.path = cols.at(1).trimmed();
        }
        if (!f.path.isEmpty())
            out.append(f);
    }
    return out;
}

QString readGitCommitFileDiff(const QString &repoRoot, const QString &commitHash,
                              const QString &relativePath, int maxBytes,
                              const Cancellation &cancel) {
    if (!validRefToken(commitHash) || relativePath.trimmed().isEmpty() || isCancelled(cancel))
        return {};
    const int bounded = qBound(1024, maxBytes, 8 * 1024 * 1024);
    const auto res = runGitCommand(
        repoRoot,
        {QStringLiteral("show"), QStringLiteral("--format="), QStringLiteral("--patch"),
         commitHash.trimmed(), QStringLiteral("--"), normalizeRelPath(relativePath)},
        cancel, bounded);
    if (!res.normalExit || res.exitCode != 0)
        return {};
    QString out = QString::fromUtf8(res.stdoutData);
    if (res.truncated)
        out += quesail::trText(QStringLiteral("\n... [差异内容已截断，超过 %1 字节]\n")).arg(bounded);
    return out;
}

GitOperationResult restoreGitFileFromRevision(const QString &repoRoot, const QString &relativePath,
                                              const QString &revision, const Cancellation &cancel) {
    if (!validRefToken(revision)) {
        GitOperationResult out;
        out.error = QStringLiteral("无效的版本引用");
        return out;
    }
    const QString clean = normalizeRelPath(relativePath);
    if (clean.isEmpty()) {
        GitOperationResult out;
        out.error = QStringLiteral("文件路径为空");
        return out;
    }
    return toOpResult(runGitCommand(repoRoot,
                                    {QStringLiteral("checkout"), revision.trimmed(), QStringLiteral("--"), clean},
                                    cancel),
                      QStringLiteral("恢复历史版本失败"));
}

QVector<GitBlameLine> readGitFileBlame(const QString &repoRoot, const QString &relativePath,
                                       int maxLines, const Cancellation &cancel) {
    QVector<GitBlameLine> result;
    if (isCancelled(cancel) || repoRoot.trimmed().isEmpty() || relativePath.trimmed().isEmpty())
        return result;
    const auto res = runGitCommand(
        repoRoot,
        {QStringLiteral("blame"), QStringLiteral("--line-porcelain"), QStringLiteral("--"), normalizeRelPath(relativePath)},
        cancel, 4 * 1024 * 1024);
    if (!res.normalExit || res.exitCode != 0)
        return result;

    const QString text = QString::fromUtf8(res.stdoutData);
    const QStringList lines = text.split(QLatin1Char('\n'));
    QHash<QString, GitBlameLine> metaByHash;
    GitBlameLine current;
    bool inHeader = false;
    for (const QString &line : lines) {
        if (isCancelled(cancel) || int(result.size()) >= maxLines)
            break;
        if (!inHeader) {
            const QStringList parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (int(parts.size()) >= 3 && int(parts.at(0).size()) >= 7) {
                current = GitBlameLine{};
                current.commitHash = parts.at(0);
                current.shortHash = current.commitHash.left(7);
                current.lineNumber = parts.at(2).toInt();
                if (metaByHash.contains(current.commitHash)) {
                    const auto &cached = metaByHash.value(current.commitHash);
                    current.author = cached.author;
                    current.dateIso = cached.dateIso;
                    current.summary = cached.summary;
                }
                inHeader = true;
            }
            continue;
        }
        if (line.startsWith(QLatin1Char('\t'))) {
            if (!current.commitHash.isEmpty()) {
                metaByHash.insert(current.commitHash, current);
                result.append(current);
            }
            inHeader = false;
            continue;
        }
        if (line.startsWith(QLatin1String("author "))) {
            current.author = line.mid(7).trimmed();
        } else if (line.startsWith(QLatin1String("author-time "))) {
            const qint64 secs = line.mid(12).trimmed().toLongLong();
            if (secs > 0)
                current.dateIso = QDateTime::fromSecsSinceEpoch(secs).toString(QStringLiteral("yyyy-MM-dd"));
        } else if (line.startsWith(QLatin1String("summary "))) {
            current.summary = line.mid(8).trimmed();
        }
    }
    return result;
}

QVector<GitStashEntry> listGitStashes(const QString &repoRoot, const Cancellation &cancel) {
    QVector<GitStashEntry> out;
    if (isCancelled(cancel) || repoRoot.trimmed().isEmpty())
        return out;
    const auto res = runGitCommand(
        repoRoot,
        {QStringLiteral("stash"), QStringLiteral("list"), QStringLiteral("--format=%gd%x1f%gs%x1e")},
        cancel, 256 * 1024);
    if (!res.normalExit || res.exitCode != 0)
        return out;
    const QList<QByteArray> records = res.stdoutData.split('\x1e');
    for (const QByteArray &raw : records) {
        const QByteArray line = raw.trimmed();
        if (line.isEmpty())
            continue;
        const QList<QByteArray> fields = line.split('\x1f');
        if (int(fields.size()) < 2)
            continue;
        GitStashEntry e;
        e.ref = QString::fromUtf8(fields.at(0)).trimmed();
        const QString subject = QString::fromUtf8(fields.at(1)).trimmed();
        const int colonIdx = subject.indexOf(QLatin1String(": "));
        if (colonIdx > 0) {
            e.branch = subject.left(colonIdx);
            e.message = subject.mid(colonIdx + 2);
        } else {
            e.message = subject;
        }
        out.append(e);
    }
    return out;
}

GitOperationResult pushGitStash(const QString &repoRoot, const QString &message,
                                bool includeUntracked, const Cancellation &cancel) {
    QStringList args{QStringLiteral("stash"), QStringLiteral("push")};
    if (includeUntracked)
        args << QStringLiteral("--include-untracked");
    if (!message.trimmed().isEmpty())
        args << QStringLiteral("-m") << message.trimmed();
    return toOpResult(runGitCommand(repoRoot, args, cancel), QStringLiteral("保存暂存栈失败"));
}

GitOperationResult applyOrPopGitStash(const QString &repoRoot, const QString &ref,
                                      bool pop, const Cancellation &cancel) {
    if (!validRefToken(ref)) {
        GitOperationResult out;
        out.error = QStringLiteral("无效的暂存栈引用");
        return out;
    }
    return toOpResult(
        runGitCommand(repoRoot,
                      {QStringLiteral("stash"), pop ? QStringLiteral("pop") : QStringLiteral("apply"), ref.trimmed()},
                      cancel),
        pop ? QStringLiteral("弹出暂存栈失败") : QStringLiteral("应用暂存栈失败"));
}

GitOperationResult dropGitStash(const QString &repoRoot, const QString &ref, const Cancellation &cancel) {
    if (!validRefToken(ref)) {
        GitOperationResult out;
        out.error = QStringLiteral("无效的暂存栈引用");
        return out;
    }
    return toOpResult(runGitCommand(repoRoot, {QStringLiteral("stash"), QStringLiteral("drop"), ref.trimmed()}, cancel),
                      QStringLiteral("删除暂存栈失败"));
}

static bool isKnownBinaryExtension(const QString &fileNameLower) {
    static const QStringList kBinaryExts = {
        QStringLiteral(".o"),      QStringLiteral(".a"),     QStringLiteral(".bin"),
        QStringLiteral(".elf"),    QStringLiteral(".so"),    QStringLiteral(".dylib"),
        QStringLiteral(".dll"),    QStringLiteral(".exe"),   QStringLiteral(".png"),
        QStringLiteral(".jpg"),    QStringLiteral(".jpeg"),  QStringLiteral(".gif"),
        QStringLiteral(".webp"),   QStringLiteral(".pdf"),   QStringLiteral(".zip"),
        QStringLiteral(".tar"),    QStringLiteral(".gz"),    QStringLiteral(".jar"),
        QStringLiteral(".class"),  QStringLiteral(".pyc"),   QStringLiteral(".wasm"),
        QStringLiteral(".ttf"),    QStringLiteral(".woff"),  QStringLiteral(".woff2"),
        QStringLiteral(".ico"),    QStringLiteral(".icns"),  QStringLiteral(".mp3"),
        QStringLiteral(".mp4"),    QStringLiteral(".mov"),   QStringLiteral(".sqlite"),
        QStringLiteral(".db"),     QStringLiteral(".map"),
    };
    for (const QString &ext : kBinaryExts) {
        if (fileNameLower.endsWith(ext))
            return true;
    }
    return false;
}

static bool shouldPruneDirectory(const QString &dirName, const QString &absDirPath) {
    static const QSet<QString> kAlwaysPruneDirs = {
        QStringLiteral(".git"),
        QStringLiteral(".svn"),
        QStringLiteral(".hg"),
        QStringLiteral("node_modules"),
        QStringLiteral(".idea"),
        QStringLiteral(".vscode"),
        QStringLiteral(".vs"),
        QStringLiteral("__pycache__"),
        QStringLiteral(".mypy_cache"),
        QStringLiteral(".pytest_cache"),
        QStringLiteral(".tox"),
        QStringLiteral(".venv"),
        QStringLiteral("venv"),
        QStringLiteral(".pio"),
        QStringLiteral(".next"),
        QStringLiteral(".nuxt"),
        QStringLiteral(".cache"),
        QStringLiteral(".cargo"),
        QStringLiteral(".espressif"),
        QStringLiteral("esp-idf"),
        QStringLiteral("toolchains"),
        QStringLiteral("CMakeFiles"),
        QStringLiteral(".gradle"),
        QStringLiteral(".dart_tool"),
        QStringLiteral("Pods"),
        QStringLiteral("DerivedData"),
        QStringLiteral("managed_components"),
    };
    if (kAlwaysPruneDirs.contains(dirName) || dirName.startsWith(QLatin1String("cmake-build-")))
        return true;

    static const QSet<QString> kConditionalBuildDirs = {
        QStringLiteral("build"),
        QStringLiteral("dist"),
        QStringLiteral("out"),
        QStringLiteral("target"),
    };
    if (kConditionalBuildDirs.contains(dirName) ||
        dirName.startsWith(QLatin1String("build-")) ||
        dirName.startsWith(QLatin1String("build_"))) {
        static const QStringList kBuildMarkers = {
            QStringLiteral("CMakeCache.txt"),
            QStringLiteral("build.ninja"),
            QStringLiteral("compile_commands.json"),
            QStringLiteral("project_description.json"),
            QStringLiteral("CMakeFiles"),
            QStringLiteral("flasher_args.json"),
            QStringLiteral(".rustc_info.json"),
            QStringLiteral("CACHEDIR.TAG"),
        };
        const QDir dir(absDirPath);
        for (const QString &marker : kBuildMarkers) {
            if (dir.exists(marker))
                return true;
        }
    }
    return false;
}

int countScriptFileLinesBounded(const QString &absolutePath, qint64 maxBytes) {
    if (maxBytes <= 0)
        return -1;
    QFileInfo fi(absolutePath);
    if (!fi.exists() || !fi.isFile() || fi.size() > maxBytes)
        return -1;
    if (isKnownBinaryExtension(fi.fileName().toLower()))
        return -1;
    if (fi.size() == 0)
        return 0;
    QFile f(absolutePath);
    if (!f.open(QIODevice::ReadOnly))
        return -1;
    int newlines = 0;
    char lastByte = '\0';
    char buf[65536];
    qint64 remaining = maxBytes;
    while (remaining > 0) {
        const qint64 n = f.read(buf, std::min<qint64>(sizeof(buf), remaining));
        if (n <= 0)
            break;
        const char *p = buf;
        const char *end = buf + n;
        while (p < end) {
            const void *hit = std::memchr(p, '\n', static_cast<size_t>(end - p));
            if (!hit)
                break;
            ++newlines;
            p = static_cast<const char *>(hit) + 1;
        }
        lastByte = buf[n - 1];
        remaining -= n;
    }
    if (!f.atEnd())
        return -1;
    return newlines + (lastByte == '\n' ? 0 : 1);
}

QVector<GitRepoTreeEntry> listGitRepositoryFiles(const QString &repoRoot, bool sqlOnly,
                                                 const QVector<GitFileStatus> &statusFiles,
                                                 int maxEntries, const Cancellation &cancel,
                                                 bool computeLineCounts) {
    QVector<GitRepoTreeEntry> entries;
    const QString cleanRoot = QDir::cleanPath(repoRoot.trimmed());
    if (cleanRoot.isEmpty() || !QFileInfo(cleanRoot).isDir())
        return entries;

    QHash<QString, GitFileStatus> statusByPath;
    QSet<QString> dirtyDirs;
    for (const auto &st : statusFiles) {
        const QString rel = normalizeRelPath(st.path);
        statusByPath.insert(rel, st);
        int slash = rel.lastIndexOf(QLatin1Char('/'));
        while (slash > 0) {
            dirtyDirs.insert(rel.left(slash));
            slash = rel.lastIndexOf(QLatin1Char('/'), slash - 1);
        }
    }

    QElapsedTimer lineCountTimer;
    lineCountTimer.start();
    int countedFiles = 0;
    constexpr int kSyncLineCountLimit = 120;
    constexpr qint64 kSyncLineCountBudgetMs = 35;
    auto maybeCountLines = [&](const QString &absPath, const QString &fileNameLower) -> int {
        if (!computeLineCounts || isCancelled(cancel) || countedFiles >= kSyncLineCountLimit ||
            lineCountTimer.elapsed() >= kSyncLineCountBudgetMs ||
            isKnownBinaryExtension(fileNameLower)) {
            return -1;
        }
        ++countedFiles;
        return countScriptFileLinesBounded(absPath);
    };

    auto sortEntries = [](QVector<GitRepoTreeEntry> &list) {
        std::sort(list.begin(), list.end(), [](const GitRepoTreeEntry &a, const GitRepoTreeEntry &b) {
            if (a.isDir != b.isDir)
                return a.isDir;
            return QString::compare(a.relativePath, b.relativePath, Qt::CaseInsensitive) < 0;
        });
    };

    // Git fast path: respect .gitignore via `git ls-files` instead of raw filesystem walking.
    const QDir rootDir(cleanRoot);
    const bool hasRepoMarker = QFileInfo::exists(rootDir.filePath(QStringLiteral(".git/HEAD"))) ||
                               QFileInfo(rootDir.filePath(QStringLiteral(".git"))).isFile();
    if (hasRepoMarker && isGitExecutableAvailable()) {
        const auto lsRes = runGitCommand(
            cleanRoot,
            {QStringLiteral("--no-optional-locks"), QStringLiteral("ls-files"),
             QStringLiteral("-z"), QStringLiteral("--cached"),
             QStringLiteral("--others"), QStringLiteral("--exclude-standard")},
            cancel, 8 * 1024 * 1024, 5000);
        if (isCancelled(cancel))
            return entries;
        if (lsRes.normalExit && !lsRes.failedToStart && lsRes.exitCode == 0) {
            QSet<QString> seenFiles;
            QSet<QString> seenDirs;
            auto ensureAncestorDirs = [&](const QString &relPath) {
                int slash = relPath.lastIndexOf(QLatin1Char('/'));
                while (slash > 0) {
                    const QString dirRel = relPath.left(slash);
                    if (seenDirs.contains(dirRel))
                        break;
                    seenDirs.insert(dirRel);
                    GitRepoTreeEntry dirEntry;
                    dirEntry.relativePath = dirRel;
                    dirEntry.absolutePath = cleanRoot + QLatin1Char('/') + dirRel;
                    dirEntry.isDir = true;
                    dirEntry.isSql = false;
                    dirEntry.hasDirtyChild = dirtyDirs.contains(dirRel);
                    entries.append(std::move(dirEntry));
                    slash = relPath.lastIndexOf(QLatin1Char('/'), slash - 1);
                }
            };
            auto addListedFile = [&](const QString &relPath) {
                if (relPath.isEmpty() || seenFiles.contains(relPath) || int(entries.size()) >= maxEntries)
                    return;
                const bool isSql = isSqlFileExtension(relPath);
                const bool hasStatus = statusByPath.contains(relPath);
                if (sqlOnly && !isSql && !hasStatus)
                    return;
                seenFiles.insert(relPath);
                const int slash = relPath.lastIndexOf(QLatin1Char('/'));
                const QString fileName = slash >= 0 ? relPath.mid(slash + 1) : relPath;
                const QString absPath = cleanRoot + QLatin1Char('/') + relPath;
                GitRepoTreeEntry entry;
                entry.relativePath = relPath;
                entry.absolutePath = absPath;
                entry.isDir = false;
                entry.isSql = isSql;
                entry.lineCount = maybeCountLines(absPath, fileName.toLower());
                if (hasStatus) {
                    const auto &st = statusByPath.value(relPath);
                    entry.statusCode = st.statusCode;
                    entry.staged = st.staged;
                    entry.unstaged = st.unstaged;
                }
                entries.append(std::move(entry));
                ensureAncestorDirs(relPath);
            };

            const QList<QByteArray> tokens = lsRes.stdoutData.split('\0');
            for (const QByteArray &raw : tokens) {
                if (isCancelled(cancel) || int(entries.size()) >= maxEntries)
                    break;
                if (raw.isEmpty())
                    continue;
                addListedFile(normalizeRelPath(QString::fromUtf8(raw)));
            }
            for (auto it = statusByPath.constBegin(); it != statusByPath.constEnd(); ++it) {
                if (isCancelled(cancel) || int(entries.size()) >= maxEntries)
                    break;
                addListedFile(it.key());
            }
            if (!sqlOnly && !isCancelled(cancel)) {
                const QFileInfoList topDirs = rootDir.entryInfoList(
                    QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::NoSort);
                for (const QFileInfo &fi : topDirs) {
                    if (int(entries.size()) >= maxEntries)
                        break;
                    const QString name = fi.fileName();
                    const QString absPath = cleanRoot + QLatin1Char('/') + name;
                    if (seenDirs.contains(name) || shouldPruneDirectory(name, absPath))
                        continue;
                    seenDirs.insert(name);
                    GitRepoTreeEntry dirEntry;
                    dirEntry.relativePath = name;
                    dirEntry.absolutePath = absPath;
                    dirEntry.isDir = true;
                    dirEntry.isSql = false;
                    dirEntry.hasDirtyChild = dirtyDirs.contains(name);
                    entries.append(std::move(dirEntry));
                }
            }
            sortEntries(entries);
            return entries;
        }
    }

    // Hardened fallback DFS for plain local folders or when `git ls-files` is unavailable.
    struct WalkFrame {
        QString abs;
        QString rel;
        int depth = 0;
    };
    constexpr int kMaxWalkDepth = 16;
    constexpr int kMaxVisitedEntries = 40000;
    constexpr qint64 kMaxWalkMs = 1500;
    QElapsedTimer walkTimer;
    walkTimer.start();
    int visited = 0;
    bool budgetExceeded = false;

    QVector<WalkFrame> stack;
    stack.append(WalkFrame{cleanRoot, QString(), 0});
    while (!stack.isEmpty() && int(entries.size()) < maxEntries && !budgetExceeded) {
        if (isCancelled(cancel))
            break;
        const WalkFrame current = stack.takeLast();
        const QDir dir(current.abs);
        const QFileInfoList children = dir.entryInfoList(
            QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden | QDir::NoSymLinks,
            QDir::NoSort);
        for (const QFileInfo &fi : children) {
            ++visited;
            if ((visited & 255) == 0 && (isCancelled(cancel) || walkTimer.elapsed() >= kMaxWalkMs)) {
                budgetExceeded = true;
                break;
            }
            if (visited >= kMaxVisitedEntries || int(entries.size()) >= maxEntries) {
                budgetExceeded = true;
                break;
            }
            const QString name = fi.fileName();
            const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
            const QString relPath = current.rel.isEmpty()
                                        ? name
                                        : (current.rel + QLatin1Char('/') + name);
            const bool isDir = fi.isDir();
            if (isDir) {
                if (current.depth >= kMaxWalkDepth || shouldPruneDirectory(name, absPath))
                    continue;
                GitRepoTreeEntry entry;
                entry.relativePath = relPath;
                entry.absolutePath = absPath;
                entry.isDir = true;
                entry.isSql = false;
                entry.hasDirtyChild = dirtyDirs.contains(relPath);
                entries.append(std::move(entry));
                stack.append(WalkFrame{absPath, relPath, current.depth + 1});
                continue;
            }
            const bool isSql = isSqlFileExtension(relPath);
            if (sqlOnly && !isSql && !statusByPath.contains(relPath))
                continue;
            GitRepoTreeEntry entry;
            entry.relativePath = relPath;
            entry.absolutePath = absPath;
            entry.isDir = false;
            entry.isSql = isSql;
            entry.lineCount = maybeCountLines(absPath, name.toLower());
            if (statusByPath.contains(relPath)) {
                const auto &st = statusByPath.value(relPath);
                entry.statusCode = st.statusCode;
                entry.staged = st.staged;
                entry.unstaged = st.unstaged;
            }
            entries.append(std::move(entry));
        }
    }

    // Prune empty directories when sqlOnly is enabled and the directory has no visible descendants.
    if (sqlOnly) {
        QSet<QString> keepDirs;
        for (const auto &e : entries) {
            if (!e.isDir) {
                int slash = e.relativePath.lastIndexOf(QLatin1Char('/'));
                while (slash > 0) {
                    keepDirs.insert(e.relativePath.left(slash));
                    slash = e.relativePath.lastIndexOf(QLatin1Char('/'), slash - 1);
                }
            }
        }
        QVector<GitRepoTreeEntry> filtered;
        filtered.reserve(int(entries.size()));
        for (const auto &e : entries) {
            if (!e.isDir || keepDirs.contains(e.relativePath))
                filtered.append(e);
        }
        entries = std::move(filtered);
    }

    sortEntries(entries);
    return entries;
}

QVector<GitCommitSafetyWarning> checkGitCommitSafety(const QString &repoRoot,
                                                     const QStringList &stagedPaths,
                                                     qint64 maxFileBytes) {
    QVector<GitCommitSafetyWarning> warnings;
    static const QStringList kSensitiveSuffixes = {
        QStringLiteral(".pem"), QStringLiteral(".key"), QStringLiteral(".p12"),
        QStringLiteral(".pfx"), QStringLiteral(".dmp"), QStringLiteral(".bak"),
        QStringLiteral(".csv"), QStringLiteral(".sqlite"), QStringLiteral(".db"),
    };
    for (const QString &rel : stagedPaths) {
        const QString clean = normalizeRelPath(rel);
        QString resolved;
        if (!isSafePathInsideRoot(repoRoot, clean, &resolved))
            continue;
        const QFileInfo fi(resolved);
        if (!fi.exists() || !fi.isFile())
            continue;
        const QString fileName = fi.fileName().toLower();
        if (fileName == QLatin1String(".env") || fileName.startsWith(QLatin1String(".env.")) ||
            fileName.startsWith(QLatin1String("id_rsa")) || fileName.startsWith(QLatin1String("id_ed25519"))) {
            warnings.append(GitCommitSafetyWarning{clean, QStringLiteral("疑似敏感凭据或环境变量文件"), fi.size()});
            continue;
        }
        for (const QString &suffix : kSensitiveSuffixes) {
            if (fileName.endsWith(suffix)) {
                warnings.append(GitCommitSafetyWarning{clean, QStringLiteral("疑似私钥或导出数据文件"), fi.size()});
                break;
            }
        }
        if (maxFileBytes > 0 && fi.size() > maxFileBytes) {
            warnings.append(GitCommitSafetyWarning{
                clean,
                quesail::trText(QStringLiteral("文件体积超过 %1 MiB")).arg(qMax<qint64>(1, maxFileBytes / (1024 * 1024))),
                fi.size()});
        }
    }
    return warnings;
}

GitOperationResult appendGitignorePattern(const QString &repoRoot, const QString &pattern) {
    GitOperationResult out;
    const QString pat = pattern.trimmed();
    if (repoRoot.trimmed().isEmpty() || pat.isEmpty() || pat.contains(QLatin1Char('\n'))) {
        out.error = QStringLiteral("无效的 .gitignore 规则");
        return out;
    }
    const QString ignorePath = QDir(repoRoot).filePath(QStringLiteral(".gitignore"));
    QString existing;
    {
        QFile rf(ignorePath);
        if (rf.open(QIODevice::ReadOnly | QIODevice::Text))
            existing = QString::fromUtf8(rf.readAll());
    }
    const QStringList lines = existing.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.trimmed() == pat) {
            out.ok = true;
            return out;
        }
    }
    QFile wf(ignorePath);
    if (!wf.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        out.error = QStringLiteral("无法写入 .gitignore");
        return out;
    }
    if (!existing.isEmpty() && !existing.endsWith(QLatin1Char('\n')))
        wf.write("\n");
    wf.write((pat + QLatin1Char('\n')).toUtf8());
    wf.close();
    out.ok = true;
    return out;
}

} // namespace quesail
