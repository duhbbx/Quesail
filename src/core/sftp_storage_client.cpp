// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sftp_storage_client.hpp"

#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTemporaryDir>

namespace quesail {
namespace {

constexpr int kSftpDefaultPort = 22;
constexpr int kMaxSftpBannerBytes = 4096;
constexpr qint64 kMaxSftpProcessOutputBytes = 4 * 1024 * 1024;
constexpr int kMaxSftpListingEntries = 20000;

QString stripControlChars(const QString &input) {
    QString out;
    out.reserve(int(input.size()));
    for (int i = 0; i < int(input.size()); ++i) {
        const ushort code = input.at(i).unicode();
        if (code < 0x20 || code == 0x7F)
            continue;
        out.append(input.at(i));
    }
    return out;
}

bool containsControlChars(const QString &input) {
    for (int i = 0; i < int(input.size()); ++i) {
        const ushort code = input.at(i).unicode();
        if (code < 0x20 || code == 0x7F)
            return true;
    }
    return false;
}

QString redactSecret(QString text, const QString &secret) {
    if (!secret.isEmpty() && text.contains(secret))
        text.replace(secret, QStringLiteral("***"));
    return text;
}

QString joinRemotePath(const QString &parentPath, const QString &name) {
    const QString base = sanitizeSftpRemotePath(parentPath);
    if (base.isEmpty() || base == QLatin1String("/"))
        return QLatin1Char('/') + name;
    return base + QLatin1Char('/') + name;
}

QString quoteSftpBatchArg(const QString &raw) {
    QString escaped;
    escaped.reserve(int(raw.size()) + 2);
    escaped.append(QLatin1Char('"'));
    for (int i = 0; i < int(raw.size()); ++i) {
        const QChar ch = raw.at(i);
        if (ch == QLatin1Char('\\') || ch == QLatin1Char('"'))
            escaped.append(QLatin1Char('\\'));
        escaped.append(ch);
    }
    escaped.append(QLatin1Char('"'));
    return escaped;
}

bool validateSftpSpec(const SftpStorageSpec &spec, QString *errorOut) {
    const QString host = stripControlChars(spec.host).trimmed();
    if (host.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("SFTP 主机地址不能为空"));
        return false;
    }
    if (spec.port <= 0 || spec.port > 65535) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("SFTP 端口无效：%1")).arg(spec.port);
        return false;
    }
    return true;
}

QString findSftpExecutable() {
    return QStandardPaths::findExecutable(QStringLiteral("sftp"));
}

struct SftpBatchResult {
    bool ok = false;
    int exitCode = -1;
    QString stdoutText;
    QString stderrText;
    QString error;
    bool truncated = false;
};

SftpBatchResult runSftpBatch(const SftpStorageSpec &spec,
                             const QStringList &commands,
                             int timeoutMs) {
    SftpBatchResult result;
    if (!validateSftpSpec(spec, &result.error))
        return result;

    const QString sftpBin = findSftpExecutable();
    if (sftpBin.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("未找到 sftp 客户端，请确认系统已安装 OpenSSH 客户端"));
        return result;
    }

    QTemporaryDir tempDir;
    tempDir.setAutoRemove(true);
    if (!tempDir.isValid()) {
        result.error = quesail::trText(QStringLiteral("无法创建 SFTP 临时批处理目录"));
        return result;
    }

    const QString batchPath = tempDir.filePath(QStringLiteral("commands.batch"));
    QFile batchFile(batchPath);
    if (!batchFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        result.error = quesail::trText(QStringLiteral("无法写入 SFTP 批处理文件"));
        return result;
    }
    QFile::setPermissions(batchPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    QByteArray batchBytes;
    for (int i = 0; i < int(commands.size()); ++i) {
        batchBytes.append(commands.at(i).toUtf8());
        batchBytes.append('\n');
    }
    if (batchFile.write(batchBytes) != batchBytes.size()) {
        batchFile.close();
        result.error = quesail::trText(QStringLiteral("写入 SFTP 批处理命令失败"));
        return result;
    }
    batchFile.close();

    const int effectiveTimeoutMs = qBound(2000, timeoutMs > 0 ? timeoutMs : spec.timeoutMs, 300000);
    const int connectTimeoutSec = qBound(2, effectiveTimeoutMs / 1000, 60);

    QStringList args;
    args << QStringLiteral("-b") << batchPath;
    args << QStringLiteral("-P") << QString::number(spec.port);
    args << QStringLiteral("-o") << QStringLiteral("StrictHostKeyChecking=accept-new");
    args << QStringLiteral("-o") << QStringLiteral("ConnectTimeout=%1").arg(connectTimeoutSec);
    args << QStringLiteral("-o") << QStringLiteral("NumberOfPasswordPrompts=1");

    const QString keyPath = spec.privateKeyPath.trimmed();
    const bool hasKey = !keyPath.isEmpty() && QFileInfo::exists(keyPath);
    if (hasKey) {
        args << QStringLiteral("-i") << keyPath;
    }

    QProcess process;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const bool useAskpass = !spec.password.isEmpty() && !hasKey;

    if (useAskpass) {
        args << QStringLiteral("-o") << QStringLiteral("BatchMode=no");
        args << QStringLiteral("-o") << QStringLiteral("PreferredAuthentications=password,keyboard-interactive");
#ifdef Q_OS_WIN
        const QString askpassPath = tempDir.filePath(QStringLiteral("askpass.cmd"));
        QFile askpassFile(askpassPath);
        if (!askpassFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            result.error = quesail::trText(QStringLiteral("无法创建 SFTP 认证辅助脚本"));
            return result;
        }
        askpassFile.write("@echo %QUESAIL_SFTP_PW%\r\n");
        askpassFile.close();
#else
        const QString askpassPath = tempDir.filePath(QStringLiteral("askpass.sh"));
        QFile askpassFile(askpassPath);
        if (!askpassFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            result.error = quesail::trText(QStringLiteral("无法创建 SFTP 认证辅助脚本"));
            return result;
        }
        askpassFile.write("#!/bin/sh\nprintf '%s\\n' \"$QUESAIL_SFTP_PW\"\n");
        askpassFile.close();
#endif
        QFile::setPermissions(askpassPath,
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        env.insert(QStringLiteral("QUESAIL_SFTP_PW"), spec.password);
        env.insert(QStringLiteral("SSH_ASKPASS"), askpassPath);
        env.insert(QStringLiteral("SSH_ASKPASS_REQUIRE"), QStringLiteral("force"));
        if (!env.contains(QStringLiteral("DISPLAY")) || env.value(QStringLiteral("DISPLAY")).isEmpty())
            env.insert(QStringLiteral("DISPLAY"), QStringLiteral(":0"));
    } else {
        args << QStringLiteral("-o") << QStringLiteral("BatchMode=yes");
    }

    const QString host = stripControlChars(spec.host).trimmed();
    const QString user = stripControlChars(spec.username).trimmed();
    const QString target = user.isEmpty() ? host : (user + QLatin1Char('@') + host);
    args << target;

    process.setProcessEnvironment(env);
    process.start(sftpBin, args);
    if (!process.waitForStarted(qMin(5000, effectiveTimeoutMs))) {
        result.error = quesail::trText(QStringLiteral("启动 sftp 进程失败：%1"))
                           .arg(redactSecret(process.errorString(), spec.password));
        return result;
    }

    QByteArray stdoutBuf;
    QByteArray stderrBuf;
    QElapsedTimer timer;
    timer.start();

    while (process.state() != QProcess::NotRunning) {
        const qint64 remaining = qint64(effectiveTimeoutMs) - timer.elapsed();
        if (remaining <= 0) {
            process.kill();
            process.waitForFinished(2000);
            result.error = quesail::trText(QStringLiteral("SFTP 操作超时（%1 ms）")).arg(effectiveTimeoutMs);
            return result;
        }
        process.waitForReadyRead(int(qMin<qint64>(200, remaining)));
        const QByteArray outChunk = process.readAllStandardOutput();
        if (!outChunk.isEmpty()) {
            const qint64 room = kMaxSftpProcessOutputBytes - qint64(stdoutBuf.size());
            if (room > 0)
                stdoutBuf.append(outChunk.left(int(room)));
            if (qint64(outChunk.size()) > room)
                result.truncated = true;
        }
        const QByteArray errChunk = process.readAllStandardError();
        if (!errChunk.isEmpty()) {
            const qint64 room = kMaxSftpProcessOutputBytes - qint64(stderrBuf.size());
            if (room > 0)
                stderrBuf.append(errChunk.left(int(room)));
        }
    }

    const QByteArray tailOut = process.readAllStandardOutput();
    if (!tailOut.isEmpty()) {
        const qint64 room = kMaxSftpProcessOutputBytes - qint64(stdoutBuf.size());
        if (room > 0)
            stdoutBuf.append(tailOut.left(int(room)));
        if (qint64(tailOut.size()) > room)
            result.truncated = true;
    }
    const QByteArray tailErr = process.readAllStandardError();
    if (!tailErr.isEmpty()) {
        const qint64 room = kMaxSftpProcessOutputBytes - qint64(stderrBuf.size());
        if (room > 0)
            stderrBuf.append(tailErr.left(int(room)));
    }

    result.stdoutText = redactSecret(QString::fromUtf8(stdoutBuf), spec.password);
    result.stderrText = redactSecret(QString::fromUtf8(stderrBuf), spec.password);
    result.exitCode = process.exitCode();

    if (process.exitStatus() != QProcess::NormalExit || result.exitCode != 0) {
        QString detail = result.stderrText.trimmed();
        if (detail.isEmpty())
            detail = result.stdoutText.trimmed();
        if (detail.isEmpty()) {
            result.error = quesail::trText(QStringLiteral("SFTP 命令执行失败（退出码 %1）"))
                               .arg(result.exitCode);
        } else {
            result.error = detail.left(1024);
        }
        return result;
    }

    result.ok = true;
    return result;
}

} // namespace

SftpStorageSpec sftpStorageSpecFromProfile(const ConnectionProfile &profile) {
    SftpStorageSpec spec;
    spec.host = profile.host.trimmed();
    if (spec.host.isEmpty())
        spec.host = profile.ssh.host.trimmed();

    if (profile.port > 0 && profile.port <= 65535)
        spec.port = profile.port;
    else if (profile.ssh.port > 0 && profile.ssh.port <= 65535)
        spec.port = profile.ssh.port;
    else
        spec.port = kSftpDefaultPort;

    spec.username = profile.user.trimmed();
    if (spec.username.isEmpty())
        spec.username = profile.ssh.user.trimmed();

    spec.password = profile.password;
    if (spec.password.isEmpty())
        spec.password = profile.ssh.password;

    spec.privateKeyPath = profile.ssh.keyFile.trimmed();

    const QString rawRoot = profile.database.trimmed();
    const QString sanitized = sanitizeSftpRemotePath(rawRoot);
    spec.rootPath = sanitized.isEmpty() ? QStringLiteral("/") : sanitized;

    if (profile.advanced.connectTimeout > 0)
        spec.timeoutMs = qBound(2000, profile.advanced.connectTimeout * 1000, 120000);
    return spec;
}

QString sanitizeSftpRemotePath(const QString &path) {
    if (containsControlChars(path))
        return {};

    QString normalized = path.trimmed();
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (normalized.isEmpty())
        return QStringLiteral("/");

    const QStringList rawParts = normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList safeParts;
    safeParts.reserve(int(rawParts.size()));
    for (int i = 0; i < int(rawParts.size()); ++i) {
        const QString part = rawParts.at(i);
        if (part == QLatin1String("."))
            continue;
        if (part == QLatin1String(".."))
            return {};
        safeParts.append(part);
    }

    if (safeParts.isEmpty())
        return QStringLiteral("/");
    return QLatin1Char('/') + safeParts.join(QLatin1Char('/'));
}

SftpStorageEntry parseSftpLongListingLine(const QString &line, const QString &parentPath) {
    SftpStorageEntry entry;
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty() ||
        trimmed.startsWith(QLatin1String("sftp>")) ||
        trimmed.startsWith(QLatin1String("total "), Qt::CaseInsensitive) ||
        trimmed.startsWith(QLatin1String("Listing "), Qt::CaseInsensitive)) {
        return entry;
    }

    // Standard POSIX `ls -l`:
    // perms links owner group size (Mon Day Time|Year | YYYY-MM-DD HH:MM) name
    static const QRegularExpression kPosixRe(
        QStringLiteral("^([bcdlps-][rwxsStT-]{9}[.@+]?)\\s+\\d+\\s+(\\S+)\\s+(\\S+)\\s+(\\d+)\\s+"
                       "((?:[A-Za-z]{3}\\s+\\d{1,2}\\s+(?:\\d{2}:\\d{2}(?::\\d{2})?|\\d{4}))|"
                       "(?:\\d{4}-\\d{2}-\\d{2}(?:\\s+\\d{2}:\\d{2}(?::\\d{2})?)?))\\s+(.+)$"));
    const QRegularExpressionMatch match = kPosixRe.match(trimmed);
    if (!match.hasMatch())
        return entry;

    const QString perms = match.captured(1);
    const QString owner = match.captured(2);
    const qint64 sizeBytes = match.captured(4).toLongLong();
    const QString modified = match.captured(5).simplified();
    QString name = match.captured(6).trimmed();

    if (perms.startsWith(QLatin1Char('l'))) {
        const int arrowIdx = name.indexOf(QStringLiteral(" -> "));
        if (arrowIdx > 0)
            name = name.left(arrowIdx).trimmed();
    }

    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String(".."))
        return entry;

    entry.permissions = perms;
    entry.owner = owner;
    entry.sizeBytes = sizeBytes < 0 ? 0 : sizeBytes;
    entry.modifiedText = modified;
    entry.isDirectory = perms.startsWith(QLatin1Char('d'));
    entry.name = name;
    entry.fullPath = joinRemotePath(parentPath, name);
    return entry;
}

bool testSftpStorageConnection(const SftpStorageSpec &spec,
                               QString *bannerOut,
                               QString *errorOut,
                               int timeoutMs) {
    if (!validateSftpSpec(spec, errorOut))
        return false;

    const int effectiveTimeoutMs = qBound(500, timeoutMs > 0 ? timeoutMs : spec.timeoutMs, 60000);
    QElapsedTimer timer;
    timer.start();

    QTcpSocket socket;
    socket.connectToHost(stripControlChars(spec.host).trimmed(), quint16(spec.port));
    if (!socket.waitForConnected(effectiveTimeoutMs)) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("无法连接 SFTP 服务器 %1:%2：%3"))
                            .arg(stripControlChars(spec.host).trimmed())
                            .arg(spec.port)
                            .arg(redactSecret(socket.errorString(), spec.password));
        }
        return false;
    }

    QByteArray buffer;
    while (buffer.size() < kMaxSftpBannerBytes) {
        const qint64 remaining = qint64(effectiveTimeoutMs) - timer.elapsed();
        if (remaining <= 0)
            break;
        if (socket.bytesAvailable() <= 0) {
            if (!socket.waitForReadyRead(int(remaining)))
                break;
        }
        const int room = kMaxSftpBannerBytes - int(buffer.size());
        buffer.append(socket.read(room));
        const int nl = buffer.indexOf('\n');
        if (nl >= 0) {
            buffer = buffer.left(nl + 1);
            break;
        }
    }
    socket.disconnectFromHost();

    const QString banner = stripControlChars(QString::fromUtf8(buffer)).trimmed();
    if (banner.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("未收到 SSH 服务握手标识（Banner）"));
        return false;
    }
    if (!banner.startsWith(QLatin1String("SSH-2.0-"))) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("无效的 SSH 握手标识：%1"))
                            .arg(banner.left(128));
        }
        return false;
    }

    if (bannerOut)
        *bannerOut = banner;
    return true;
}

QVector<SftpStorageEntry> listSftpStorageDirectory(const SftpStorageSpec &spec,
                                                   const QString &path,
                                                   QString *errorOut,
                                                   int timeoutMs) {
    QVector<SftpStorageEntry> entries;
    const QString safePath = sanitizeSftpRemotePath(path);
    if (safePath.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("非法的远程路径"));
        return entries;
    }

    const QStringList commands = {
        QStringLiteral("ls -l %1").arg(quoteSftpBatchArg(safePath))
    };
    const SftpBatchResult res = runSftpBatch(spec, commands, timeoutMs);
    if (!res.ok) {
        if (errorOut)
            *errorOut = res.error;
        return entries;
    }

    const QStringList lines = res.stdoutText.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        if (int(entries.size()) >= kMaxSftpListingEntries)
            break;
        const SftpStorageEntry entry = parseSftpLongListingLine(lines.at(i), safePath);
        if (!entry.name.isEmpty())
            entries.append(entry);
    }
    return entries;
}

SftpStorageOpResult downloadSftpStorageFile(const SftpStorageSpec &spec,
                                            const QString &remotePath,
                                            const QString &localPath,
                                            int timeoutMs) {
    SftpStorageOpResult out;
    const QString safeRemote = sanitizeSftpRemotePath(remotePath);
    if (safeRemote.isEmpty() || safeRemote == QLatin1String("/")) {
        out.error = quesail::trText(QStringLiteral("非法的远程文件路径"));
        return out;
    }
    const QString trimmedLocal = localPath.trimmed();
    if (trimmedLocal.isEmpty() || containsControlChars(trimmedLocal)) {
        out.error = quesail::trText(QStringLiteral("非法的本地目标路径"));
        return out;
    }

    const QStringList commands = {
        QStringLiteral("get %1 %2").arg(quoteSftpBatchArg(safeRemote),
                                        quoteSftpBatchArg(QDir::toNativeSeparators(trimmedLocal)))
    };
    const SftpBatchResult res = runSftpBatch(spec, commands, timeoutMs);
    if (!res.ok) {
        out.error = res.error;
        return out;
    }

    const QFileInfo info(trimmedLocal);
    out.ok = true;
    out.bytesTransferred = info.exists() ? info.size() : 0;
    out.message = quesail::trText(QStringLiteral("已下载 %1")).arg(safeRemote);
    return out;
}

SftpStorageOpResult uploadSftpStorageFile(const SftpStorageSpec &spec,
                                          const QString &localPath,
                                          const QString &remotePath,
                                          int timeoutMs) {
    SftpStorageOpResult out;
    const QString safeRemote = sanitizeSftpRemotePath(remotePath);
    if (safeRemote.isEmpty() || safeRemote == QLatin1String("/")) {
        out.error = quesail::trText(QStringLiteral("非法的远程目标路径"));
        return out;
    }
    const QString trimmedLocal = localPath.trimmed();
    const QFileInfo localInfo(trimmedLocal);
    if (trimmedLocal.isEmpty() || containsControlChars(trimmedLocal) || !localInfo.exists() || !localInfo.isFile()) {
        out.error = quesail::trText(QStringLiteral("本地源文件不存在或无效"));
        return out;
    }

    const QStringList commands = {
        QStringLiteral("put %1 %2").arg(quoteSftpBatchArg(QDir::toNativeSeparators(trimmedLocal)),
                                        quoteSftpBatchArg(safeRemote))
    };
    const SftpBatchResult res = runSftpBatch(spec, commands, timeoutMs);
    if (!res.ok) {
        out.error = res.error;
        return out;
    }

    out.ok = true;
    out.bytesTransferred = localInfo.size();
    out.message = quesail::trText(QStringLiteral("已上传 %1")).arg(safeRemote);
    return out;
}

SftpStorageOpResult mkdirSftpStorage(const SftpStorageSpec &spec,
                                     const QString &remotePath,
                                     int timeoutMs) {
    SftpStorageOpResult out;
    const QString safeRemote = sanitizeSftpRemotePath(remotePath);
    if (safeRemote.isEmpty() || safeRemote == QLatin1String("/")) {
        out.error = quesail::trText(QStringLiteral("非法的远程目录路径"));
        return out;
    }

    const QStringList commands = {
        QStringLiteral("mkdir %1").arg(quoteSftpBatchArg(safeRemote))
    };
    const SftpBatchResult res = runSftpBatch(spec, commands, timeoutMs);
    if (!res.ok) {
        out.error = res.error;
        return out;
    }

    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已创建目录 %1")).arg(safeRemote);
    return out;
}

SftpStorageOpResult renameSftpStorageEntry(const SftpStorageSpec &spec,
                                           const QString &srcPath,
                                           const QString &dstPath,
                                           int timeoutMs) {
    SftpStorageOpResult out;
    const QString safeSrc = sanitizeSftpRemotePath(srcPath);
    const QString safeDst = sanitizeSftpRemotePath(dstPath);
    if (safeSrc.isEmpty() || safeSrc == QLatin1String("/") ||
        safeDst.isEmpty() || safeDst == QLatin1String("/")) {
        out.error = quesail::trText(QStringLiteral("非法的重命名路径"));
        return out;
    }

    const QStringList commands = {
        QStringLiteral("rename %1 %2").arg(quoteSftpBatchArg(safeSrc), quoteSftpBatchArg(safeDst))
    };
    const SftpBatchResult res = runSftpBatch(spec, commands, timeoutMs);
    if (!res.ok) {
        out.error = res.error;
        return out;
    }

    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已重命名为 %1")).arg(safeDst);
    return out;
}

SftpStorageOpResult deleteSftpStorageEntry(const SftpStorageSpec &spec,
                                           const QString &remotePath,
                                           bool isDirectory,
                                           int timeoutMs) {
    SftpStorageOpResult out;
    const QString safeRemote = sanitizeSftpRemotePath(remotePath);
    if (safeRemote.isEmpty() || safeRemote == QLatin1String("/")) {
        out.error = quesail::trText(QStringLiteral("非法的删除路径"));
        return out;
    }

    const QStringList commands = {
        QStringLiteral("%1 %2").arg(isDirectory ? QStringLiteral("rmdir") : QStringLiteral("rm"),
                                    quoteSftpBatchArg(safeRemote))
    };
    const SftpBatchResult res = runSftpBatch(spec, commands, timeoutMs);
    if (!res.ok) {
        out.error = res.error;
        return out;
    }

    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已删除 %1")).arg(safeRemote);
    return out;
}

} // namespace quesail
