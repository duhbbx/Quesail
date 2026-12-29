// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "remote_desktop_tools.hpp"
#include "quesail/i18n.hpp"

#include <QTcpSocket>

namespace quesail {

bool probeVncServer(const QString &host, int port, QString *bannerOut, QString *errorOut, int timeoutMs) {
    QTcpSocket sock;
    sock.connectToHost(host.trimmed(), quint16(port > 0 ? port : 5900));
    if (!sock.waitForConnected(timeoutMs)) {
        if (errorOut) *errorOut = sock.errorString();
        return false;
    }
    if (!sock.waitForReadyRead(timeoutMs)) {
        if (errorOut) *errorOut = QStringLiteral("等待 VNC RFB 欢迎消息超时");
        return false;
    }
    const QByteArray banner = sock.read(64).trimmed();
    sock.close();
    if (!banner.startsWith("RFB ")) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("非有效的 VNC RFB 服务响应：%1")).arg(QString::fromLatin1(banner));
        return false;
    }
    if (bannerOut) *bannerOut = QString::fromLatin1(banner);
    return true;
}

bool probeRdpServer(const QString &host, int port, QString *protocolInfoOut, QString *errorOut, int timeoutMs) {
    QTcpSocket sock;
    sock.connectToHost(host.trimmed(), quint16(port > 0 ? port : 3389));
    if (!sock.waitForConnected(timeoutMs)) {
        if (errorOut) *errorOut = sock.errorString();
        return false;
    }
    // Minimal TPKT + X.224 Connection Request with RDP Negotiation Request (TLS/NLA).
    static const unsigned char kRdpConnReq[] = {
        0x03, 0x00, 0x00, 0x13, // TPKT header (len=19)
        0x0E,                   // X.224 length indicator
        0xE0,                   // X.224 CR (Connection Request)
        0x00, 0x00,             // dst-ref
        0x00, 0x00,             // src-ref
        0x00,                   // class/options
        0x01, 0x00, 0x08, 0x00, // RDP_NEG_REQ
        0x03, 0x00, 0x00, 0x00  // PROTOCOL_SSL | PROTOCOL_HYBRID
    };
    sock.write(reinterpret_cast<const char *>(kRdpConnReq), sizeof(kRdpConnReq));
    if (!sock.waitForBytesWritten(timeoutMs)) {
        if (errorOut) *errorOut = sock.errorString();
        return false;
    }
    if (!sock.waitForReadyRead(timeoutMs)) {
        if (errorOut) *errorOut = QStringLiteral("等待 RDP X.224 响应超时");
        return false;
    }
    const QByteArray resp = sock.read(64);
    sock.close();
    if (resp.size() < 7 || quint8(resp.at(0)) != 0x03 || quint8(resp.at(5)) != 0xD0) {
        if (errorOut) *errorOut = QStringLiteral("未收到有效的 RDP X.224 Connection Confirm");
        return false;
    }
    if (protocolInfoOut) *protocolInfoOut = QStringLiteral("RDP X.224 Confirmed (TPKT)");
    return true;
}

QString buildRdpFileContent(const RemoteDesktopSession &session) {
    // Passwords are NEVER written to .rdp session files.
    const QString fullAddr = (session.port > 0 && session.port != 3389)
        ? QStringLiteral("%1:%2").arg(session.host.trimmed()).arg(session.port)
        : session.host.trimmed();
    QStringList lines;
    lines << QStringLiteral("full address:s:%1").arg(fullAddr);
    lines << QStringLiteral("prompt for credentials:i:1");
    lines << QStringLiteral("authentication level:i:2");
    if (!session.username.trimmed().isEmpty()) {
        const QString user = session.domain.trimmed().isEmpty()
            ? session.username.trimmed()
            : QStringLiteral("%1\\%2").arg(session.domain.trimmed(), session.username.trimmed());
        lines << QStringLiteral("username:s:%1").arg(user);
    }
    if (session.fullScreen) {
        lines << QStringLiteral("screen mode id:i:2");
    } else {
        lines << QStringLiteral("screen mode id:i:1");
        if (session.width > 0 && session.height > 0) {
            lines << QStringLiteral("desktopwidth:i:%1").arg(session.width);
            lines << QStringLiteral("desktopheight:i:%1").arg(session.height);
        }
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString buildRemoteDesktopLaunchCommand(bool isRdp, const RemoteDesktopSession &session, const QString &rdpFilePath) {
    if (!isRdp) {
        const int port = session.port > 0 ? session.port : 5900;
        const QString target = session.username.trimmed().isEmpty()
            ? QStringLiteral("vnc://%1:%2").arg(session.host.trimmed()).arg(port)
            : QStringLiteral("vnc://%1@%2:%3").arg(session.username.trimmed(), session.host.trimmed()).arg(port);
#ifdef Q_OS_MAC
        return QStringLiteral("open \"%1\"").arg(target);
#elif defined(Q_OS_WIN)
        return QStringLiteral("start \"\" \"%1\"").arg(target);
#else
        return QStringLiteral("vncviewer %1:%2").arg(session.host.trimmed()).arg(port);
#endif
    }
#ifdef Q_OS_MAC
    return rdpFilePath.isEmpty()
        ? QStringLiteral("open \"rdp://full%%20address=s:%1:%2\"").arg(session.host.trimmed()).arg(session.port > 0 ? session.port : 3389)
        : QStringLiteral("open \"%1\"").arg(rdpFilePath);
#elif defined(Q_OS_WIN)
    return rdpFilePath.isEmpty()
        ? QStringLiteral("mstsc /v:%1:%2").arg(session.host.trimmed()).arg(session.port > 0 ? session.port : 3389)
        : QStringLiteral("mstsc \"%1\"").arg(rdpFilePath);
#else
    return QStringLiteral("xfreerdp /v:%1:%2").arg(session.host.trimmed()).arg(session.port > 0 ? session.port : 3389);
#endif
}

} // namespace quesail
