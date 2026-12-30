// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/smb_client.hpp"

#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFileDevice>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTemporaryFile>
#include <QUuid>

namespace quesail {
namespace {

constexpr int kSmbDefaultPort = 445;
constexpr int kNetBiosHeaderSize = 4;
constexpr int kSmb2HeaderSize = 64;
constexpr int kMaxSmbProbeResponseBytes = 64 * 1024;
constexpr qint64 kMaxSmbClientOutputBytes = 4 * 1024 * 1024;

void appendLe16(QByteArray &buf, quint16 v) {
    buf.append(char(v & 0xFF));
    buf.append(char((v >> 8) & 0xFF));
}

void appendLe32(QByteArray &buf, quint32 v) {
    buf.append(char(v & 0xFF));
    buf.append(char((v >> 8) & 0xFF));
    buf.append(char((v >> 16) & 0xFF));
    buf.append(char((v >> 24) & 0xFF));
}

void appendLe64(QByteArray &buf, quint64 v) {
    appendLe32(buf, quint32(v & 0xFFFFFFFFULL));
    appendLe32(buf, quint32((v >> 32) & 0xFFFFFFFFULL));
}

quint16 readLe16(const QByteArray &buf, int offset) {
    const unsigned char lo = static_cast<unsigned char>(buf.at(offset));
    const unsigned char hi = static_cast<unsigned char>(buf.at(offset + 1));
    return quint16(lo | (quint16(hi) << 8));
}

quint32 readBe24(const QByteArray &buf, int offset) {
    const unsigned char b0 = static_cast<unsigned char>(buf.at(offset));
    const unsigned char b1 = static_cast<unsigned char>(buf.at(offset + 1));
    const unsigned char b2 = static_cast<unsigned char>(buf.at(offset + 2));
    return (quint32(b0) << 16) | (quint32(b1) << 8) | quint32(b2);
}

QString stripControlChars(const QString &input) {
    QString out;
    out.reserve(int(input.size()));
    for (const QChar ch : input) {
        const ushort code = ch.unicode();
        if (code < 0x20 || code == 0x7F)
            continue;
        out.append(ch);
    }
    return out;
}

QString redactSecret(QString text, const QString &secret) {
    if (!secret.isEmpty() && text.contains(secret))
        text.replace(secret, QStringLiteral("***"));
    return text;
}

void splitDomainAndUser(const QString &rawUser, QString *domainOut, QString *userOut) {
    const QString cleaned = stripControlChars(rawUser).trimmed();
    int sep = cleaned.indexOf(QLatin1Char('\\'));
    if (sep < 0)
        sep = cleaned.indexOf(QLatin1Char(';'));
    if (sep > 0) {
        *domainOut = cleaned.left(sep).trimmed();
        *userOut = cleaned.mid(sep + 1).trimmed();
    } else {
        *userOut = cleaned;
    }
}

void splitAuthorityHostPort(const QString &authority, int defaultPort, QString *hostOut, int *portOut) {
    const QString cleaned = stripControlChars(authority).trimmed();
    if (cleaned.startsWith(QLatin1Char('['))) {
        const int close = cleaned.indexOf(QLatin1Char(']'));
        if (close > 0) {
            *hostOut = cleaned.mid(1, close - 1).trimmed();
            if (close + 1 < int(cleaned.size()) && cleaned.at(close + 1) == QLatin1Char(':')) {
                bool ok = false;
                const int parsed = cleaned.mid(close + 2).toInt(&ok);
                *portOut = (ok && parsed > 0 && parsed <= 65535) ? parsed : defaultPort;
            } else {
                *portOut = defaultPort;
            }
            return;
        }
    }
    const int colon = cleaned.lastIndexOf(QLatin1Char(':'));
    if (colon > 0 && cleaned.indexOf(QLatin1Char(':')) == colon) {
        bool ok = false;
        const int parsed = cleaned.mid(colon + 1).toInt(&ok);
        if (ok && parsed > 0 && parsed <= 65535) {
            *hostOut = cleaned.left(colon).trimmed();
            *portOut = parsed;
            return;
        }
    }
    *hostOut = cleaned;
    *portOut = defaultPort;
}

QString quoteSmbCmdArg(const QString &raw) {
    QString s = stripControlChars(raw);
    s.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    s.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + s + QLatin1Char('"');
}

QString smbDialectName(quint16 dialect) {
    switch (dialect) {
    case 0x0202: return QStringLiteral("SMB 2.0.2");
    case 0x0210: return QStringLiteral("SMB 2.1");
    case 0x0300: return QStringLiteral("SMB 3.0");
    case 0x0302: return QStringLiteral("SMB 3.0.2");
    case 0x0311: return QStringLiteral("SMB 3.1.1");
    case 0x02FF: return QStringLiteral("SMB 2.x");
    default:
        return QStringLiteral("SMB2 (0x%1)").arg(QString::number(dialect, 16).toUpper().rightJustified(4, QLatin1Char('0')));
    }
}

struct SmbClientExecResult {
    bool started = false;
    bool timedOut = false;
    int exitCode = -1;
    QString stdoutText;
    QString stderrText;
    QString error;
};

SmbClientExecResult runSmbClient(const SmbConnectionSpec &spec,
                                 const QStringList &args,
                                 int timeoutMs) {
    SmbClientExecResult res;
    const QString exe = QStandardPaths::findExecutable(QStringLiteral("smbclient"));
    if (exe.isEmpty()) {
        res.error = quesail::trText(QStringLiteral("未检测到 smbclient 工具，请安装 Samba 客户端后重试"));
        return res;
    }

    QStringList fullArgs = args;
    QTemporaryFile authFile(QDir::tempPath() + QStringLiteral("/quesail-smb-auth-XXXXXX"));
    authFile.setAutoRemove(true);

    if (!spec.username.trimmed().isEmpty()) {
        if (!authFile.open()) {
            res.error = quesail::trText(QStringLiteral("无法创建临时 SMB 认证文件"));
            return res;
        }
        // Restrict file permissions to owner read/write (0600) before writing credentials.
        authFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QByteArray creds;
        creds += "username = " + stripControlChars(spec.username).toUtf8() + "\n";
        creds += "password = " + stripControlChars(spec.password).toUtf8() + "\n";
        if (!spec.domain.trimmed().isEmpty())
            creds += "domain = " + stripControlChars(spec.domain).toUtf8() + "\n";
        if (authFile.write(creds) != creds.size() || !authFile.flush()) {
            res.error = quesail::trText(QStringLiteral("无法写入临时 SMB 认证文件"));
            return res;
        }
        authFile.close();
        fullArgs << QStringLiteral("-A") << authFile.fileName();
    } else {
        fullArgs << QStringLiteral("-N");
    }

    QProcess proc;
    proc.start(exe, fullArgs);
    if (!proc.waitForStarted(qMin(timeoutMs, 5000))) {
        res.error = quesail::trText(QStringLiteral("无法启动 smbclient：%1")).arg(proc.errorString());
        return res;
    }
    res.started = true;
    const int waitMs = timeoutMs > 0 ? timeoutMs : 15000;
    if (!proc.waitForFinished(waitMs)) {
        res.timedOut = true;
        proc.kill();
        proc.waitForFinished(2000);
        res.error = quesail::trText(QStringLiteral("smbclient 操作超时"));
        return res;
    }
    res.exitCode = proc.exitCode();
    QByteArray outBytes = proc.readAllStandardOutput();
    if (outBytes.size() > kMaxSmbClientOutputBytes)
        outBytes = outBytes.left(int(kMaxSmbClientOutputBytes));
    QByteArray errBytes = proc.readAllStandardError();
    if (errBytes.size() > kMaxSmbClientOutputBytes)
        errBytes = errBytes.left(int(kMaxSmbClientOutputBytes));
    res.stdoutText = redactSecret(QString::fromUtf8(outBytes), spec.password);
    res.stderrText = redactSecret(QString::fromUtf8(errBytes), spec.password);
    if (res.exitCode != 0) {
        QString detail = res.stderrText.trimmed();
        if (detail.isEmpty())
            detail = res.stdoutText.trimmed();
        res.error = detail.isEmpty()
            ? quesail::trText(QStringLiteral("smbclient 返回错误码 %1")).arg(res.exitCode)
            : detail;
    }
    return res;
}

QString buildShareUnc(const SmbConnectionSpec &spec, QString *errorOut) {
    const QString host = stripControlChars(spec.host).trimmed();
    const QString share = stripControlChars(spec.share).trimmed();
    if (host.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请填写 SMB 主机地址"));
        return {};
    }
    if (share.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请选择 SMB 共享目录"));
        return {};
    }
    return QStringLiteral("//%1/%2").arg(host, share);
}

QString buildServerUnc(const SmbConnectionSpec &spec, QString *errorOut) {
    const QString host = stripControlChars(spec.host).trimmed();
    if (host.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请填写 SMB 主机地址"));
        return {};
    }
    return QStringLiteral("//%1").arg(host);
}

int effectiveSmbPort(const SmbConnectionSpec &spec) {
    return (spec.port > 0 && spec.port <= 65535) ? spec.port : kSmbDefaultPort;
}

} // namespace

QString sanitizeSmbPath(const QString &path) {
    QString cleaned = stripControlChars(path);
    cleaned.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QStringList rawParts = cleaned.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList safeParts;
    safeParts.reserve(int(rawParts.size()));
    for (const QString &part : rawParts) {
        const QString seg = part.trimmed();
        if (seg.isEmpty() || seg == QLatin1String(".") || seg == QLatin1String(".."))
            continue;
        safeParts.append(seg);
    }
    return safeParts.join(QLatin1Char('/'));
}

SmbConnectionSpec parseSmbUrl(const QString &url) {
    SmbConnectionSpec spec;
    QString rest = stripControlChars(url).trimmed();
    bool hasScheme = false;
    if (rest.startsWith(QStringLiteral("smb://"), Qt::CaseInsensitive)) {
        rest = rest.mid(6);
        hasScheme = true;
    } else if (rest.startsWith(QStringLiteral("cifs://"), Qt::CaseInsensitive)) {
        rest = rest.mid(7);
        hasScheme = true;
    } else if (rest.startsWith(QStringLiteral("//"))) {
        rest = rest.mid(2);
    } else if (rest.startsWith(QStringLiteral("\\\\"))) {
        rest = rest.mid(2);
    }
    if (!hasScheme)
        rest.replace(QLatin1Char('\\'), QLatin1Char('/'));

    const int slashIdx = rest.indexOf(QLatin1Char('/'));
    QString authority = slashIdx >= 0 ? rest.left(slashIdx) : rest;
    QString tail = slashIdx >= 0 ? rest.mid(slashIdx + 1) : QString{};
    if (hasScheme)
        tail.replace(QLatin1Char('\\'), QLatin1Char('/'));

    // Extract optional user (never extract or retain embedded password from URLs).
    const int atIdx = authority.lastIndexOf(QLatin1Char('@'));
    if (atIdx >= 0) {
        const QString userInfo = authority.left(atIdx);
        authority = authority.mid(atIdx + 1);
        const int pwColon = userInfo.indexOf(QLatin1Char(':'));
        const QString rawUser = pwColon >= 0 ? userInfo.left(pwColon) : userInfo;
        splitDomainAndUser(rawUser, &spec.domain, &spec.username);
    }

    splitAuthorityHostPort(authority, kSmbDefaultPort, &spec.host, &spec.port);

    if (!tail.isEmpty()) {
        const QStringList parts = tail.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (!parts.isEmpty()) {
            const QString first = parts.at(0).trimmed();
            if (first != QLatin1String(".") && first != QLatin1String("..")) {
                spec.share = first;
                if (int(parts.size()) > 1) {
                    QStringList sub;
                    for (int i = 1; i < int(parts.size()); ++i)
                        sub.append(parts.at(i));
                    spec.path = sanitizeSmbPath(sub.join(QLatin1Char('/')));
                }
            }
        }
    }
    return spec;
}

SmbConnectionSpec smbConnectionSpecFromProfile(const ConnectionProfile &profile) {
    SmbConnectionSpec spec;
    const QString rawHost = profile.host.trimmed();
    if (rawHost.startsWith(QStringLiteral("smb://"), Qt::CaseInsensitive) ||
        rawHost.startsWith(QStringLiteral("cifs://"), Qt::CaseInsensitive) ||
        rawHost.startsWith(QStringLiteral("//")) ||
        rawHost.startsWith(QStringLiteral("\\\\"))) {
        spec = parseSmbUrl(rawHost);
        if (profile.port > 0 && profile.port <= 65535 && spec.port == kSmbDefaultPort)
            spec.port = profile.port;
    } else {
        splitAuthorityHostPort(rawHost,
                               (profile.port > 0 && profile.port <= 65535) ? profile.port : kSmbDefaultPort,
                               &spec.host,
                               &spec.port);
    }

    if (!profile.user.trimmed().isEmpty())
        splitDomainAndUser(profile.user, &spec.domain, &spec.username);
    // Session-only password from profile; never logged or persisted here.
    spec.password = profile.password;

    const QString bucket = sanitizeSmbPath(profile.objectStorage.bucket);
    const QString dbPath = sanitizeSmbPath(profile.database);
    if (!bucket.isEmpty()) {
        const int slash = bucket.indexOf(QLatin1Char('/'));
        if (slash >= 0) {
            spec.share = bucket.left(slash);
            const QString bucketSub = sanitizeSmbPath(bucket.mid(slash + 1));
            spec.path = dbPath.isEmpty() ? bucketSub : sanitizeSmbPath(bucketSub + QLatin1Char('/') + dbPath);
        } else {
            spec.share = bucket;
            if (!dbPath.isEmpty())
                spec.path = dbPath;
        }
    } else if (!dbPath.isEmpty() && spec.share.isEmpty()) {
        const int slash = dbPath.indexOf(QLatin1Char('/'));
        if (slash >= 0) {
            spec.share = dbPath.left(slash);
            spec.path = sanitizeSmbPath(dbPath.mid(slash + 1));
        } else {
            spec.share = dbPath;
        }
    }
    return spec;
}

QByteArray buildSmb2NegotiatePacket() {
    // MS-SMB2 Section 2.2.3 SMB2 NEGOTIATE Request targeting 2.0.2, 2.1, 3.0, 3.1.1.
    QByteArray smb;
    smb.reserve(172);

    // SMB2 Packet Header (64 bytes)
    smb.append('\xFE');
    smb.append('S');
    smb.append('M');
    smb.append('B');
    appendLe16(smb, 64);      // StructureSize
    appendLe16(smb, 0);       // CreditCharge
    appendLe32(smb, 0);       // Status / ChannelSequence + Reserved
    appendLe16(smb, 0x0000);  // Command: SMB2_NEGOTIATE
    appendLe16(smb, 1);       // CreditRequest
    appendLe32(smb, 0);       // Flags
    appendLe32(smb, 0);       // NextCommand
    appendLe64(smb, 0);       // MessageId
    appendLe32(smb, 0);       // Reserved (ProcessId)
    appendLe32(smb, 0);       // TreeId
    appendLe64(smb, 0);       // SessionId
    smb.append(QByteArray(16, '\0')); // Signature

    // SMB2 NEGOTIATE Request fixed body (36 bytes)
    appendLe16(smb, 36);      // StructureSize
    appendLe16(smb, 4);       // DialectCount
    appendLe16(smb, 0x0001);  // SecurityMode: signing enabled
    appendLe16(smb, 0);       // Reserved
    appendLe32(smb, 0);       // Capabilities
    smb.append(QUuid::createUuid().toRfc4122()); // ClientGuid (16 bytes)
    // Offset = 64 (header) + 36 (body) + 8 (4 dialects) + 4 (8-byte alignment pad) = 112
    appendLe32(smb, 112);     // NegotiateContextOffset
    appendLe16(smb, 2);       // NegotiateContextCount
    appendLe16(smb, 0);       // Reserved2

    // Dialects (8 bytes)
    appendLe16(smb, 0x0202);  // SMB 2.0.2
    appendLe16(smb, 0x0210);  // SMB 2.1
    appendLe16(smb, 0x0300);  // SMB 3.0
    appendLe16(smb, 0x0311);  // SMB 3.1.1

    // Padding to 8-byte boundary (4 bytes -> offset 112)
    smb.append(QByteArray(4, '\0'));

    // Context 1: SMB2_PREAUTH_INTEGRITY_CAPABILITIES (8 + 38 = 46 bytes + 2 pad = 48 bytes)
    appendLe16(smb, 0x0001);  // ContextType
    appendLe16(smb, 38);      // DataLength
    appendLe32(smb, 0);       // Reserved
    appendLe16(smb, 1);       // HashAlgorithmCount
    appendLe16(smb, 32);      // SaltLength
    appendLe16(smb, 0x0001);  // SHA-512
    const QByteArray salt1 = QUuid::createUuid().toRfc4122();
    const QByteArray salt2 = QUuid::createUuid().toRfc4122();
    smb.append(salt1);
    smb.append(salt2);
    smb.append(QByteArray(2, '\0')); // 8-byte alignment pad -> offset 160

    // Context 2: SMB2_ENCRYPTION_CAPABILITIES (8 + 4 = 12 bytes)
    appendLe16(smb, 0x0002);  // ContextType
    appendLe16(smb, 4);       // DataLength
    appendLe32(smb, 0);       // Reserved
    appendLe16(smb, 1);       // CipherCount
    appendLe16(smb, 0x0002);  // AES-128-GCM

    // NetBIOS Direct TCP session header (4 bytes: 0x00 + 24-bit big-endian length)
    const quint32 len = quint32(smb.size());
    QByteArray packet;
    packet.reserve(kNetBiosHeaderSize + int(len));
    packet.append('\x00');
    packet.append(char((len >> 16) & 0xFF));
    packet.append(char((len >> 8) & 0xFF));
    packet.append(char(len & 0xFF));
    packet.append(smb);
    return packet;
}

bool validateSmb2NegotiateResponse(const QByteArray &raw) {
    if (int(raw.size()) < kNetBiosHeaderSize + kSmb2HeaderSize)
        return false;
    if (static_cast<unsigned char>(raw.at(0)) != 0x00)
        return false;
    const quint32 nbLen = readBe24(raw, 1);
    if (nbLen < quint32(kSmb2HeaderSize))
        return false;
    if (quint32(int(raw.size()) - kNetBiosHeaderSize) < nbLen)
        return false;
    static const char kMagic[4] = {'\xFE', 'S', 'M', 'B'};
    if (raw.at(4) != kMagic[0] || raw.at(5) != kMagic[1] ||
        raw.at(6) != kMagic[2] || raw.at(7) != kMagic[3]) {
        return false;
    }
    const quint16 structSize = readLe16(raw, 8);
    return structSize == quint16(kSmb2HeaderSize);
}

QVector<SmbShareInfo> parseSmbclientShareList(const QString &output) {
    QVector<SmbShareInfo> shares;
    static const QRegularExpression rowRe(
        QStringLiteral("^\\s+(.+?)\\s+(Disk|IPC|Printer)(?:\\s+(.*))?$"));
    const QStringList lines = output.split(QLatin1Char('\n'));
    bool inTable = false;
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            if (inTable && !shares.isEmpty())
                break;
            continue;
        }
        if (trimmed.startsWith(QStringLiteral("---"))) {
            inTable = true;
            continue;
        }
        const auto m = rowRe.match(line);
        if (!m.hasMatch())
            continue;
        SmbShareInfo info;
        info.name = m.captured(1).trimmed();
        info.type = m.captured(2).trimmed();
        info.comment = m.captured(3).trimmed();
        if (!info.name.isEmpty())
            shares.append(info);
    }
    return shares;
}

QVector<SmbEntry> parseSmbclientDirList(const QString &output, const QString &parentPath) {
    QVector<SmbEntry> entries;
    static const QRegularExpression rowRe(
        QStringLiteral("^\\s+(.+?)\\s+([DAHSRN]+)\\s+(\\d+)\\s+([A-Z][a-z]{2}\\s+[A-Z][a-z]{2}\\s+\\d{1,2}\\s+\\d{2}:\\d{2}:\\d{2}\\s+\\d{4})\\s*$"));
    const QString base = sanitizeSmbPath(parentPath);
    const QStringList lines = output.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        const auto m = rowRe.match(line);
        if (!m.hasMatch())
            continue;
        const QString name = m.captured(1).trimmed();
        if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String(".."))
            continue;
        SmbEntry entry;
        entry.name = name;
        entry.attributes = m.captured(2).trimmed();
        entry.isDirectory = entry.attributes.contains(QLatin1Char('D'));
        entry.sizeBytes = m.captured(3).toLongLong();
        entry.modifiedText = m.captured(4).trimmed();
        entry.fullPath = base.isEmpty() ? sanitizeSmbPath(name) : sanitizeSmbPath(base + QLatin1Char('/') + name);
        entries.append(entry);
    }
    return entries;
}

bool testSmbConnection(const SmbConnectionSpec &spec,
                       QString *serverInfoOut,
                       QString *errorOut,
                       int timeoutMs) {
    const QString host = stripControlChars(spec.host).trimmed();
    if (host.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请填写 SMB 主机地址"));
        return false;
    }
    const int port = effectiveSmbPort(spec);
    const int effectiveTimeout = timeoutMs > 0 ? timeoutMs : 6000;

    QTcpSocket sock;
    sock.connectToHost(host, quint16(port));
    if (!sock.waitForConnected(effectiveTimeout)) {
        if (errorOut)
            *errorOut = redactSecret(sock.errorString(), spec.password);
        return false;
    }

    const QByteArray req = buildSmb2NegotiatePacket();
    if (sock.write(req) != req.size() || !sock.waitForBytesWritten(effectiveTimeout)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("发送 SMB2 协商请求失败"));
        return false;
    }

    QElapsedTimer timer;
    timer.start();
    QByteArray raw;
    int expectedTotal = -1;
    while (timer.elapsed() < effectiveTimeout) {
        if (expectedTotal < 0 && int(raw.size()) >= kNetBiosHeaderSize) {
            if (static_cast<unsigned char>(raw.at(0)) != 0x00) {
                if (errorOut)
                    *errorOut = quesail::trText(QStringLiteral("目标端口未返回有效的 NetBIOS/SMB2 响应"));
                return false;
            }
            const quint32 nbLen = readBe24(raw, 1);
            if (nbLen < quint32(kSmb2HeaderSize) || nbLen > quint32(kMaxSmbProbeResponseBytes)) {
                if (errorOut)
                    *errorOut = quesail::trText(QStringLiteral("SMB2 响应长度异常"));
                return false;
            }
            expectedTotal = kNetBiosHeaderSize + int(nbLen);
        }
        if (expectedTotal > 0 && int(raw.size()) >= expectedTotal)
            break;
        const int rem = qMax(50, effectiveTimeout - int(timer.elapsed()));
        if (!sock.waitForReadyRead(rem))
            break;
        raw += sock.readAll();
        if (int(raw.size()) > kMaxSmbProbeResponseBytes + kNetBiosHeaderSize) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("SMB2 响应超出大小限制"));
            return false;
        }
    }
    sock.close();

    if (!validateSmb2NegotiateResponse(raw)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("目标服务未通过 SMB2 协议握手校验"));
        return false;
    }

    if (serverInfoOut) {
        // SMB2 NEGOTIATE Response DialectRevision sits at body offset 4 (packet offset 4 + 64 + 4 = 72).
        if (int(raw.size()) >= kNetBiosHeaderSize + kSmb2HeaderSize + 6) {
            const quint16 dialect = readLe16(raw, kNetBiosHeaderSize + kSmb2HeaderSize + 4);
            *serverInfoOut = smbDialectName(dialect);
        } else {
            *serverInfoOut = QStringLiteral("SMB2");
        }
    }
    return true;
}

QVector<SmbShareInfo> listSmbShares(const SmbConnectionSpec &spec,
                                    QString *errorOut,
                                    int timeoutMs) {
    const QString serverUnc = buildServerUnc(spec, errorOut);
    if (serverUnc.isEmpty())
        return {};
    const QStringList args{
        QStringLiteral("-L"), serverUnc,
        QStringLiteral("-p"), QString::number(effectiveSmbPort(spec))
    };
    const auto res = runSmbClient(spec, args, timeoutMs);
    if (!res.error.isEmpty()) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseSmbclientShareList(res.stdoutText);
}

QVector<SmbEntry> listSmbDirectory(const SmbConnectionSpec &spec,
                                   const QString &path,
                                   QString *errorOut,
                                   int timeoutMs) {
    const QString shareUnc = buildShareUnc(spec, errorOut);
    if (shareUnc.isEmpty())
        return {};
    const QString safeDir = sanitizeSmbPath(path.isEmpty() ? spec.path : path);
    const QString cmd = safeDir.isEmpty()
        ? QStringLiteral("ls")
        : QStringLiteral("cd %1; ls").arg(quoteSmbCmdArg(safeDir));
    const QStringList args{
        shareUnc,
        QStringLiteral("-p"), QString::number(effectiveSmbPort(spec)),
        QStringLiteral("-c"), cmd
    };
    const auto res = runSmbClient(spec, args, timeoutMs);
    if (!res.error.isEmpty()) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseSmbclientDirList(res.stdoutText, safeDir);
}

SmbOpResult downloadSmbFile(const SmbConnectionSpec &spec,
                            const QString &remotePath,
                            const QString &localPath,
                            int timeoutMs) {
    SmbOpResult out;
    const QString shareUnc = buildShareUnc(spec, &out.error);
    if (shareUnc.isEmpty())
        return out;
    const QString safeRemote = sanitizeSmbPath(remotePath);
    if (safeRemote.isEmpty() || localPath.trimmed().isEmpty()) {
        out.error = quesail::trText(QStringLiteral("无效的远程或本地文件路径"));
        return out;
    }
    const QString cmd = QStringLiteral("get %1 %2")
        .arg(quoteSmbCmdArg(safeRemote), quoteSmbCmdArg(localPath));
    const QStringList args{
        shareUnc,
        QStringLiteral("-p"), QString::number(effectiveSmbPort(spec)),
        QStringLiteral("-c"), cmd
    };
    const auto res = runSmbClient(spec, args, timeoutMs);
    if (!res.error.isEmpty()) {
        out.error = res.error;
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已下载：%1")).arg(safeRemote);
    return out;
}

SmbOpResult uploadSmbFile(const SmbConnectionSpec &spec,
                          const QString &localPath,
                          const QString &remotePath,
                          int timeoutMs) {
    SmbOpResult out;
    const QString shareUnc = buildShareUnc(spec, &out.error);
    if (shareUnc.isEmpty())
        return out;
    const QFileInfo fi(localPath);
    if (!fi.exists() || !fi.isFile()) {
        out.error = quesail::trText(QStringLiteral("本地文件不存在或不可读取"));
        return out;
    }
    const QString safeRemote = sanitizeSmbPath(remotePath);
    if (safeRemote.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("无效的远程文件路径"));
        return out;
    }
    const QString cmd = QStringLiteral("put %1 %2")
        .arg(quoteSmbCmdArg(localPath), quoteSmbCmdArg(safeRemote));
    const QStringList args{
        shareUnc,
        QStringLiteral("-p"), QString::number(effectiveSmbPort(spec)),
        QStringLiteral("-c"), cmd
    };
    const auto res = runSmbClient(spec, args, timeoutMs);
    if (!res.error.isEmpty()) {
        out.error = res.error;
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已上传：%1")).arg(safeRemote);
    return out;
}

SmbOpResult mkdirSmb(const SmbConnectionSpec &spec,
                     const QString &remotePath,
                     int timeoutMs) {
    SmbOpResult out;
    const QString shareUnc = buildShareUnc(spec, &out.error);
    if (shareUnc.isEmpty())
        return out;
    const QString safeRemote = sanitizeSmbPath(remotePath);
    if (safeRemote.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("目录路径不能为空"));
        return out;
    }
    const QStringList args{
        shareUnc,
        QStringLiteral("-p"), QString::number(effectiveSmbPort(spec)),
        QStringLiteral("-c"), QStringLiteral("mkdir %1").arg(quoteSmbCmdArg(safeRemote))
    };
    const auto res = runSmbClient(spec, args, timeoutMs);
    if (!res.error.isEmpty()) {
        out.error = res.error;
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已创建目录：%1")).arg(safeRemote);
    return out;
}

SmbOpResult deleteSmbEntry(const SmbConnectionSpec &spec,
                           const QString &remotePath,
                           bool isDirectory,
                           int timeoutMs) {
    SmbOpResult out;
    const QString shareUnc = buildShareUnc(spec, &out.error);
    if (shareUnc.isEmpty())
        return out;
    const QString safeRemote = sanitizeSmbPath(remotePath);
    if (safeRemote.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("路径不能为空"));
        return out;
    }
    const QString verb = isDirectory ? QStringLiteral("rmdir") : QStringLiteral("del");
    const QStringList args{
        shareUnc,
        QStringLiteral("-p"), QString::number(effectiveSmbPort(spec)),
        QStringLiteral("-c"), QStringLiteral("%1 %2").arg(verb, quoteSmbCmdArg(safeRemote))
    };
    const auto res = runSmbClient(spec, args, timeoutMs);
    if (!res.error.isEmpty()) {
        out.error = res.error;
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已删除：%1")).arg(safeRemote);
    return out;
}

SmbOpResult renameSmbEntry(const SmbConnectionSpec &spec,
                           const QString &srcPath,
                           const QString &dstPath,
                           int timeoutMs) {
    SmbOpResult out;
    const QString shareUnc = buildShareUnc(spec, &out.error);
    if (shareUnc.isEmpty())
        return out;
    const QString safeSrc = sanitizeSmbPath(srcPath);
    const QString safeDst = sanitizeSmbPath(dstPath);
    if (safeSrc.isEmpty() || safeDst.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("源路径和目标路径不能为空"));
        return out;
    }
    const QStringList args{
        shareUnc,
        QStringLiteral("-p"), QString::number(effectiveSmbPort(spec)),
        QStringLiteral("-c"), QStringLiteral("rename %1 %2").arg(quoteSmbCmdArg(safeSrc), quoteSmbCmdArg(safeDst))
    };
    const auto res = runSmbClient(spec, args, timeoutMs);
    if (!res.error.isEmpty()) {
        out.error = res.error;
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已重命名为：%1")).arg(safeDst);
    return out;
}

} // namespace quesail
