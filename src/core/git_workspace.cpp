#include "quesail/git_workspace.hpp"
#include "git_workspace_internal.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QStringList>

#include <algorithm>

namespace quesail {
namespace git_internal {

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

static void appendBounded(QByteArray &target, const QByteArray &chunk, qsizetype maxBytes, bool *truncated = nullptr) {
    if (chunk.isEmpty())
        return;
    if (target.size() >= maxBytes) {
        if (truncated)
            *truncated = true;
        return;
    }
    const qsizetype remaining = maxBytes - target.size();
    if (chunk.size() > remaining) {
        target.append(chunk.constData(), static_cast<int>(remaining));
        if (truncated)
            *truncated = true;
    } else {
        target.append(chunk);
    }
}

GitCommandResult runGitCommand(const QString &workingDir, const QStringList &args, const Cancellation &cancel,
                               qsizetype maxStdoutBytes, int timeoutMs, const QByteArray &stdinData) {
    GitCommandResult result;
    if (isCancelled(cancel)) {
        result.cancelled = true;
        result.error = QStringLiteral("操作已取消");
        return result;
    }

    QFileInfo dirInfo(workingDir);
    if (!dirInfo.exists() || !dirInfo.isDir()) {
        result.error = QStringLiteral("目录不存在");
        return result;
    }

    const QString gitBin = resolvedGitExecutable();
    if (gitBin.isEmpty()) {
        result.failedToStart = true;
        result.error = QStringLiteral("无法启动 git 命令，请确认已安装 Git");
        return result;
    }

    QProcess process;
    process.setWorkingDirectory(dirInfo.absoluteFilePath());
    if (stdinData.isEmpty())
        process.setStandardInputFile(QProcess::nullDevice());
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    process.setProcessEnvironment(env);

    QStringList fullArgs;
    fullArgs.reserve(int(args.size()) + 2);
    fullArgs << QStringLiteral("-c") << QStringLiteral("core.quotePath=false");
    fullArgs.append(args);

    QElapsedTimer timer;
    timer.start();

    process.start(gitBin, fullArgs);
    if (!process.waitForStarted(3000)) {
        result.failedToStart = true;
        result.error = process.errorString().isEmpty()
                           ? QStringLiteral("无法启动 git 命令，请确认已安装 Git")
                           : process.errorString();
        return result;
    }

    if (!stdinData.isEmpty()) {
        process.write(stdinData);
        process.closeWriteChannel();
    }

    while (process.state() != QProcess::NotRunning) {
        if (isCancelled(cancel)) {
            process.kill();
            process.waitForFinished(150);
            result.cancelled = true;
            result.error = QStringLiteral("操作已取消");
            return result;
        }
        if (timer.elapsed() > timeoutMs) {
            process.kill();
            process.waitForFinished(150);
            result.error = QStringLiteral("Git 命令执行超时");
            return result;
        }
        process.waitForReadyRead(10);
        appendBounded(result.stdoutData, process.readAllStandardOutput(), maxStdoutBytes, &result.truncated);
        appendBounded(result.stderrData, process.readAllStandardError(), kMaxStderrBytes);
    }

    appendBounded(result.stdoutData, process.readAllStandardOutput(), maxStdoutBytes, &result.truncated);
    appendBounded(result.stderrData, process.readAllStandardError(), kMaxStderrBytes);

    result.normalExit = (process.exitStatus() == QProcess::NormalExit);
    result.exitCode = process.exitCode();
    if (!result.normalExit && result.error.isEmpty())
        result.error = QStringLiteral("Git 进程异常退出");
    return result;
}

QString resolvedGitExecutable() {
    static QMutex mutex;
    static QByteArray cachedPathEnv;
    static QString cachedExecutable;
    static bool initialized = false;
    const QByteArray currentPathEnv = qgetenv("PATH");
    {
        QMutexLocker locker(&mutex);
        if (initialized && cachedPathEnv == currentPathEnv)
            return cachedExecutable;
    }
    const QString executable = QStandardPaths::findExecutable(QStringLiteral("git"));
    {
        QMutexLocker locker(&mutex);
        initialized = true;
        cachedPathEnv = currentPathEnv;
        cachedExecutable = executable;
    }
    return executable;
}

bool isSqlFileExtension(const QString &path) {
    const int slash = qMax(path.lastIndexOf(QLatin1Char('/')), path.lastIndexOf(QLatin1Char('\\')));
    const int dot = path.lastIndexOf(QLatin1Char('.'));
    if (dot <= slash || dot + 1 >= int(path.size()))
        return false;
    const QString ext = path.mid(dot + 1).toLower();
    static const QStringList kSqlExtensions = {
        QStringLiteral("sql"),   QStringLiteral("ddl"),   QStringLiteral("dml"),
        QStringLiteral("psql"),  QStringLiteral("plsql"), QStringLiteral("tsql"),
        QStringLiteral("mysql"), QStringLiteral("cql"),   QStringLiteral("hql"),
        QStringLiteral("prc"),   QStringLiteral("fnc"),   QStringLiteral("trg"),
        QStringLiteral("vw"),    QStringLiteral("pks"),   QStringLiteral("pkb"),
    };
    return kSqlExtensions.contains(ext);
}

bool isSafePathInsideRoot(const QString &repoRoot, const QString &relativePath, QString *resolvedPath) {
    if (repoRoot.trimmed().isEmpty() || relativePath.trimmed().isEmpty())
        return false;
    if (QDir::isAbsolutePath(relativePath) || relativePath.contains(QLatin1Char('\0')))
        return false;
    const QString cleanRoot = QDir::cleanPath(QFileInfo(repoRoot).absoluteFilePath());
    const QString candidate = QDir::cleanPath(QDir(cleanRoot).filePath(relativePath));
    if (candidate == cleanRoot)
        return false;
    if (!candidate.startsWith(cleanRoot + QLatin1Char('/')))
        return false;
    const QString rootCanon = QFileInfo(cleanRoot).canonicalFilePath();
    const QFileInfo candInfo(candidate);
    if (candInfo.exists() && !rootCanon.isEmpty()) {
        const QString candCanon = candInfo.canonicalFilePath();
        if (!candCanon.isEmpty() && !candCanon.startsWith(rootCanon + QLatin1Char('/')))
            return false;
    }
    if (resolvedPath)
        *resolvedPath = candidate;
    return true;
}

} // namespace git_internal

namespace {
using git_internal::isCancelled;
using git_internal::runGitCommand;
inline bool isSqlExtension(const QString &path) { return git_internal::isSqlFileExtension(path); }

QString extractFieldTail(const QString &line, int spaceSeparatedPrefixFields) {
    int spaces = 0;
    const qsizetype len = line.size();
    for (qsizetype i = 0; i < len; ++i) {
        if (line.at(i) == QLatin1Char(' ')) {
            ++spaces;
            if (spaces == spaceSeparatedPrefixFields)
                return line.mid(i + 1);
        }
    }
    return {};
}

QString formatStatusCode(QChar x, QChar y) {
    const bool hasX = (x != QLatin1Char('.'));
    const bool hasY = (y != QLatin1Char('.'));
    if (hasX && hasY)
        return QString(x) + QString(y);
    if (hasX)
        return QString(x);
    if (hasY)
        return QString(y);
    return {};
}

QString resolveDetachedHeadLabel(const QString &repoRoot, const Cancellation &cancel) {
    const auto res = runGitCommand(repoRoot,
                                   {QStringLiteral("rev-parse"), QStringLiteral("--short"), QStringLiteral("HEAD")},
                                   cancel, 4096, 5000);
    if (res.normalExit && res.exitCode == 0) {
        const QString shortRev = QString::fromUtf8(res.stdoutData).trimmed();
        if (!shortRev.isEmpty())
            return QStringLiteral("HEAD (%1)").arg(shortRev);
    }
    return QStringLiteral("(detached)");
}

QString formatUntrackedPreview(const QString &repoRoot, const QString &relativePath, int maxBytes) {
    const QDir rootDir(repoRoot);
    const QString rootCanonical = QFileInfo(rootDir.absolutePath()).canonicalFilePath();
    const QString targetPath = QDir::cleanPath(rootDir.filePath(relativePath));
    const QFileInfo targetInfo(targetPath);
    if (!targetInfo.exists() || !targetInfo.isFile())
        return {};

    const QString targetCanonical = targetInfo.canonicalFilePath();
    if (!rootCanonical.isEmpty() && !targetCanonical.isEmpty()) {
        if (!targetCanonical.startsWith(rootCanonical + QLatin1Char('/')) && targetCanonical != rootCanonical)
            return {};
    }

    QFile file(targetPath);
    if (!file.open(QIODevice::ReadOnly))
        return {};

    const QByteArray raw = file.read(maxBytes + 1);
    const bool truncated = raw.size() > maxBytes;
    const QByteArray bounded = truncated ? raw.left(maxBytes) : raw;

    if (bounded.contains('\0')) {
        return quesail::trText(QStringLiteral("--- /dev/null\n+++ b/%1\n[二进制文件，跳过文本差异预览]"))
            .arg(relativePath);
    }

    const QString content = QString::fromUtf8(bounded);
    const QStringList lines = content.split(QLatin1Char('\n'));
    QString out = QStringLiteral("--- /dev/null\n+++ b/%1\n@@ -0,0 +1,%2 @@\n")
                      .arg(relativePath)
                      .arg(std::max<qsizetype>(1, lines.size()));
    for (qsizetype i = 0; i < lines.size(); ++i) {
        QString line = lines.at(i);
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        if (i + 1 == lines.size() && line.isEmpty() && content.endsWith(QLatin1Char('\n')))
            break;
        out += QLatin1Char('+') + line + QLatin1Char('\n');
    }
    if (truncated)
        out += quesail::trText(QStringLiteral("\n... [预览已截断，超过 %1 字节]\n")).arg(maxBytes);
    return out;
}

} // namespace

bool isGitExecutableAvailable() {
    return !git_internal::resolvedGitExecutable().isEmpty();
}

GitWorkspaceSummary inspectGitWorkspace(const QString &directory, const Cancellation &cancel, int timeoutMs) {
    GitWorkspaceSummary summary;
    if (isCancelled(cancel)) {
        summary.error = QStringLiteral("操作已取消");
        return summary;
    }

    const QString trimmed = directory.trimmed();
    if (trimmed.isEmpty()) {
        summary.error = QStringLiteral("请选择仓库目录");
        return summary;
    }

    const QFileInfo dirInfo(trimmed);
    if (!dirInfo.exists()) {
        summary.error = quesail::trText(QStringLiteral("目录不存在：%1")).arg(trimmed);
        return summary;
    }
    const QString workDir = dirInfo.isDir() ? dirInfo.absoluteFilePath() : dirInfo.absolutePath();
    const QString cleanWorkDir = QDir::cleanPath(workDir);

    // Fast path: direct .git/ directory with HEAD avoids spawning git rev-parse.
    const QDir directRootDir(cleanWorkDir);
    const QFileInfo directDotGit(directRootDir.filePath(QStringLiteral(".git")));
    bool usedDirectRoot = false;
    bool foundMarker = false;
    if (directDotGit.exists() && directDotGit.isDir() &&
        QFileInfo::exists(directRootDir.filePath(QStringLiteral(".git/HEAD")))) {
        foundMarker = true;
        usedDirectRoot = true;
    } else {
        // Fast upward .git marker walk to avoid spawning git for plain local folders.
        QDir markerDir(cleanWorkDir);
        for (int depth = 0; depth < 64; ++depth) {
            if (markerDir.exists(QStringLiteral(".git"))) {
                foundMarker = true;
                break;
            }
            if (!markerDir.cdUp())
                break;
        }
    }
    if (!foundMarker) {
        summary.isGitRepo = false;
        summary.gitAvailable = isGitExecutableAvailable();
        summary.repoRoot = cleanWorkDir;
        summary.error = QStringLiteral("当前目录不是 Git 仓库");
        return summary;
    }

    if (!isGitExecutableAvailable()) {
        summary.isGitRepo = false;
        summary.gitAvailable = false;
        summary.repoRoot = cleanWorkDir;
        summary.error = QStringLiteral("未检测到 Git");
        return summary;
    }

    const int effectiveTimeoutMs = qMax(1000, timeoutMs);
    QString candidateRoot;
    if (usedDirectRoot) {
        const QString canon = QFileInfo(cleanWorkDir).canonicalFilePath();
        candidateRoot = QDir::cleanPath(canon.isEmpty() ? cleanWorkDir : canon);
    } else {
        const auto topRes =
            runGitCommand(workDir, {QStringLiteral("rev-parse"), QStringLiteral("--show-toplevel")},
                          cancel, 65536, qMin(effectiveTimeoutMs, 5000));
        if (topRes.cancelled) {
            summary.error = QStringLiteral("操作已取消");
            return summary;
        }
        if (topRes.failedToStart || !topRes.normalExit || topRes.exitCode != 0) {
            summary.isGitRepo = false;
            summary.gitAvailable = !topRes.failedToStart;
            summary.repoRoot = cleanWorkDir;
            const QString errText = QString::fromUtf8(topRes.stderrData).trimmed();
            if (!topRes.error.isEmpty())
                summary.error = topRes.error;
            else if (errText.contains(QLatin1String("not a git repository"), Qt::CaseInsensitive))
                summary.error = QStringLiteral("当前目录不是 Git 仓库");
            else
                summary.error = errText.isEmpty() ? QStringLiteral("无法识别 Git 仓库") : errText;
            return summary;
        }
        candidateRoot = QDir::cleanPath(QString::fromUtf8(topRes.stdoutData).trimmed());
    }

    auto statusRes = runGitCommand(
        candidateRoot,
        {QStringLiteral("--no-optional-locks"), QStringLiteral("status"),
         QStringLiteral("--porcelain=v2"), QStringLiteral("--branch"), QStringLiteral("-z"),
         QStringLiteral("--no-renames"), QStringLiteral("--ignore-submodules=dirty")},
        cancel, 4 * 1024 * 1024, effectiveTimeoutMs);
    if (!statusRes.cancelled && !statusRes.failedToStart && statusRes.exitCode == 129) {
        statusRes = runGitCommand(
            candidateRoot,
            {QStringLiteral("status"), QStringLiteral("--porcelain=v2"),
             QStringLiteral("--branch"), QStringLiteral("-z")},
            cancel, 4 * 1024 * 1024, effectiveTimeoutMs);
    }
    if (statusRes.cancelled) {
        summary.isGitRepo = false;
        summary.error = QStringLiteral("操作已取消");
        return summary;
    }
    if (statusRes.failedToStart || !statusRes.normalExit || statusRes.exitCode != 0) {
        const QString errText = QString::fromUtf8(statusRes.stderrData).trimmed();
        summary.repoRoot = candidateRoot;
        if (usedDirectRoot && errText.contains(QLatin1String("not a git repository"), Qt::CaseInsensitive)) {
            summary.isGitRepo = false;
            summary.error = QStringLiteral("当前目录不是 Git 仓库");
            return summary;
        }
        summary.isGitRepo = !usedDirectRoot && !statusRes.failedToStart;
        summary.gitAvailable = !statusRes.failedToStart;
        summary.error = !statusRes.error.isEmpty() ? statusRes.error
                        : !errText.isEmpty()        ? errText
                                                    : QStringLiteral("读取 Git 工作区状态失败");
        return summary;
    }

    summary.isGitRepo = true;
    summary.repoRoot = candidateRoot;

    const QList<QByteArray> tokens = statusRes.stdoutData.split('\0');
    for (qsizetype i = 0; i < tokens.size(); ++i) {
        if (isCancelled(cancel)) {
            summary.error = QStringLiteral("操作已取消");
            return summary;
        }
        const QByteArray &rawToken = tokens.at(i);
        if (rawToken.isEmpty())
            continue;

        const QString line = QString::fromUtf8(rawToken);
        if (line.startsWith(QLatin1String("# branch.head "))) {
            const QString head = line.mid(14).trimmed();
            summary.branch = (head == QLatin1String("(detached)"))
                                 ? resolveDetachedHeadLabel(summary.repoRoot, cancel)
                                 : head;
            continue;
        }
        if (line.startsWith(QLatin1String("# branch.ab "))) {
            const QStringList parts = line.mid(12).split(QLatin1Char(' '), Qt::SkipEmptyParts);
            for (const QString &part : parts) {
                if (part.startsWith(QLatin1Char('+')))
                    summary.ahead = part.mid(1).toInt();
                else if (part.startsWith(QLatin1Char('-')))
                    summary.behind = part.mid(1).toInt();
            }
            continue;
        }
        if (line.startsWith(QLatin1String("# ")))
            continue;

        GitFileStatus item;
        if (line.startsWith(QLatin1String("1 ")) && line.size() >= 5) {
            const QChar x = line.at(2);
            const QChar y = line.at(3);
            item.staged = (x != QLatin1Char('.'));
            item.unstaged = (y != QLatin1Char('.'));
            item.statusCode = formatStatusCode(x, y);
            item.path = extractFieldTail(line, 8);
        } else if (line.startsWith(QLatin1String("2 ")) && line.size() >= 5) {
            const QChar x = line.at(2);
            const QChar y = line.at(3);
            item.staged = (x != QLatin1Char('.'));
            item.unstaged = (y != QLatin1Char('.'));
            item.statusCode = formatStatusCode(x, y);
            item.path = extractFieldTail(line, 9);
            // Porcelain v2 -z emits <origPath> as the next NUL-terminated token.
            if (i + 1 < tokens.size())
                ++i;
        } else if (line.startsWith(QLatin1String("u ")) && line.size() >= 5) {
            const QChar x = line.at(2);
            const QChar y = line.at(3);
            item.staged = (x != QLatin1Char('.'));
            item.unstaged = (y != QLatin1Char('.'));
            item.statusCode = formatStatusCode(x, y);
            item.path = extractFieldTail(line, 10);
        } else if (line.startsWith(QLatin1String("? "))) {
            item.statusCode = QStringLiteral("??");
            item.staged = false;
            item.unstaged = true;
            item.path = line.mid(2);
        } else {
            continue;
        }

        if (!item.path.isEmpty()) {
            item.isSql = isSqlExtension(item.path);
            summary.files.append(std::move(item));
        }
    }

    return summary;
}

QString readGitFileDiff(const QString &repoRoot, const QString &relativePath, bool staged, int maxBytes,
                        const Cancellation &cancel) {
    if (isCancelled(cancel))
        return {};

    const QString cleanRoot = repoRoot.trimmed();
    const QString cleanPath = relativePath.trimmed();
    if (cleanRoot.isEmpty() || cleanPath.isEmpty())
        return {};

    const int boundedMax = qBound(1024, maxBytes, 16 * 1024 * 1024);

    QStringList args;
    args << QStringLiteral("diff") << QStringLiteral("--no-color");
    if (staged)
        args << QStringLiteral("--cached");
    args << QStringLiteral("--") << cleanPath;

    const auto diffRes = runGitCommand(cleanRoot, args, cancel, boundedMax);
    if (diffRes.cancelled || diffRes.failedToStart || !diffRes.normalExit)
        return {};

    if (diffRes.stdoutData.isEmpty() && diffRes.exitCode == 0 && !staged) {
        const auto stRes = runGitCommand(
            cleanRoot,
            {QStringLiteral("status"), QStringLiteral("--porcelain=v1"), QStringLiteral("-z"),
             QStringLiteral("--"), cleanPath},
            cancel, 8192, 5000);
        if (stRes.normalExit && stRes.exitCode == 0 && stRes.stdoutData.startsWith("?? "))
            return formatUntrackedPreview(cleanRoot, cleanPath, boundedMax);
    }

    QString text = QString::fromUtf8(diffRes.stdoutData);
    if (diffRes.truncated)
        text += quesail::trText(QStringLiteral("\n... [差异内容已截断，超过 %1 字节]\n")).arg(boundedMax);
    return text;
}

QVector<GitCommitEntry> listGitHistory(const QString &repoRoot, const QString &relativePath, int maxCommits,
                                       const Cancellation &cancel) {
    QVector<GitCommitEntry> entries;
    if (isCancelled(cancel))
        return entries;

    const QString cleanRoot = repoRoot.trimmed();
    if (cleanRoot.isEmpty())
        return entries;

    const int boundedCommits = qBound(1, maxCommits, 500);

    QStringList args;
    args << QStringLiteral("log")
         << QStringLiteral("--max-count=%1").arg(boundedCommits)
         << QStringLiteral("--date=iso-strict")
         << QStringLiteral("--format=%H%x1f%h%x1f%an%x1f%aI%x1f%s%x1e");

    const QString cleanPath = relativePath.trimmed();
    if (!cleanPath.isEmpty())
        args << QStringLiteral("--") << cleanPath;

    const auto logRes = runGitCommand(cleanRoot, args, cancel, 2 * 1024 * 1024);
    if (logRes.cancelled || logRes.failedToStart || !logRes.normalExit || logRes.exitCode != 0)
        return entries;

    const QList<QByteArray> records = logRes.stdoutData.split('\x1e');
    entries.reserve(std::min<qsizetype>(records.size(), boundedCommits));
    for (const QByteArray &rawRecord : records) {
        if (isCancelled(cancel))
            break;
        const QByteArray trimmedRecord = rawRecord.trimmed();
        if (trimmedRecord.isEmpty())
            continue;
        const QList<QByteArray> fields = trimmedRecord.split('\x1f');
        if (fields.size() < 5)
            continue;
        GitCommitEntry entry;
        entry.hash = QString::fromUtf8(fields.at(0)).trimmed();
        entry.shortHash = QString::fromUtf8(fields.at(1)).trimmed();
        entry.author = QString::fromUtf8(fields.at(2)).trimmed();
        entry.dateIso = QString::fromUtf8(fields.at(3)).trimmed();
        entry.subject = QString::fromUtf8(fields.at(4)).trimmed();
        if (!entry.hash.isEmpty())
            entries.append(std::move(entry));
    }
    return entries;
}

} // namespace quesail
