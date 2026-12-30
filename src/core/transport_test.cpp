// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/transport_test.hpp"

#include "quesail/brand_compatibility.hpp"
#include "quesail/database_types.hpp"
#include "quesail/http_tunnel.hpp"
#include "quesail/i18n.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/ssh_session.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "quesail/vault_secret_client.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSsl>
#include <QSslCertificate>
#include <QSslCipher>
#include <QSslConfiguration>
#include <QSslError>
#include <QSslKey>
#include <QSslSocket>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kPollSliceMs = 100;
constexpr int kMaxPemBytes = 2 * 1024 * 1024;
constexpr quint32 kMySqlClientSsl = 0x00000800u;
constexpr quint32 kMySqlSslRequestFlags = 0x0008a605u;

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

int clampedTimeoutMs(const ConnectionProfile &profile) {
    return std::clamp(profile.advanced.connectTimeout, 2, 15) * 1000;
}

QByteArray readBoundedFile(const QString &path, const QString &label, QString *errorOut) {
    const QFileInfo info(path);
    if (!info.exists()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("%1文件不存在：%2")).arg(label, path);
        return {};
    }
    if (!info.isFile() || !info.isReadable()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("%1文件不可读：%2")).arg(label, path);
        return {};
    }
    if (info.size() <= 0 || info.size() > kMaxPemBytes) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("%1文件大小无效：%2")).arg(label, path);
        return {};
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("无法打开%1文件：%2")).arg(label, path);
        return {};
    }
    return file.read(kMaxPemBytes);
}

QList<QSslCertificate> loadCertsFromData(const QByteArray &data) {
    QList<QSslCertificate> certs = QSslCertificate::fromData(data, QSsl::Pem);
    if (certs.isEmpty())
        certs = QSslCertificate::fromData(data, QSsl::Der);
    return certs;
}

QSslKey loadPrivateKeyFromData(const QByteArray &data) {
    const QSsl::KeyAlgorithm algos[] = {QSsl::Rsa, QSsl::Ec, QSsl::Dsa};
    const QSsl::EncodingFormat formats[] = {QSsl::Pem, QSsl::Der};
    for (int f = 0; f < 2; ++f) {
        for (int a = 0; a < 3; ++a) {
            QSslKey key(data, algos[a], formats[f], QSsl::PrivateKey);
            if (!key.isNull())
                return key;
        }
    }
    return {};
}

QString certCommonName(const QSslCertificate &cert, bool issuer) {
    const QStringList list = issuer
        ? cert.issuerInfo(QSslCertificate::CommonName)
        : cert.subjectInfo(QSslCertificate::CommonName);
    if (!list.isEmpty() && !list.at(0).trimmed().isEmpty())
        return list.at(0).trimmed();
    const QStringList org = issuer
        ? cert.issuerInfo(QSslCertificate::Organization)
        : cert.subjectInfo(QSslCertificate::Organization);
    return org.isEmpty() ? QString{} : org.at(0).trimmed();
}

QString protocolDisplayName(QSsl::SslProtocol proto) {
    switch (proto) {
    case QSsl::TlsV1_3: return QStringLiteral("TLS 1.3");
    case QSsl::TlsV1_2: return QStringLiteral("TLS 1.2");
    case QSsl::TlsV1_1: return QStringLiteral("TLS 1.1");
    case QSsl::TlsV1_0: return QStringLiteral("TLS 1.0");
    default: return QStringLiteral("TLS");
    }
}

void tryLoadSshSecrets(ConnectionProfile &copy) {
    if (hasRememberedSecrets(copy) && !copy.secretsLoaded &&
        (copy.ssh.password.isEmpty() || copy.ssh.passphrase.isEmpty() ||
         (copy.secretReference.saveVaultAuthSecret && copy.secretReference.vaultAuthSecret.isEmpty()))) {
        // Only fetch remembered secrets needed for SSH; ignore missing DB password errors.
        const bool origSaveDb = copy.savePassword;
        copy.savePassword = false;
        try {
            if (hasRememberedSecrets(copy))
                loadConnectionSecrets(copy);
        } catch (const std::exception &) {
        }
        copy.savePassword = origSaveDb;
    }
    resolveTransportExternalSecrets(copy);
}

bool waitTcpConnected(QAbstractSocket &socket, int timeoutMs, const Cancellation &cancel) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (isCancelled(cancel)) {
            socket.abort();
            return false;
        }
        if (socket.state() == QAbstractSocket::ConnectedState)
            return true;
        if (socket.waitForConnected(kPollSliceMs))
            return true;
        if (socket.state() == QAbstractSocket::UnconnectedState)
            return false;
    }
    socket.abort();
    return false;
}

bool waitBytesAvailable(QAbstractSocket &socket, int needed, int timeoutMs, const Cancellation &cancel) {
    QElapsedTimer timer;
    timer.start();
    while (socket.bytesAvailable() < needed && timer.elapsed() < timeoutMs) {
        if (isCancelled(cancel)) {
            socket.abort();
            return false;
        }
        const int remain = std::max(1, std::min(kPollSliceMs, int(timeoutMs - timer.elapsed())));
        if (!socket.waitForReadyRead(remain) && socket.state() == QAbstractSocket::UnconnectedState)
            return false;
    }
    return socket.bytesAvailable() >= needed;
}

bool waitSslEncrypted(QSslSocket &socket, int timeoutMs, const Cancellation &cancel) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (isCancelled(cancel)) {
            socket.abort();
            return false;
        }
        if (socket.isEncrypted())
            return true;
        if (socket.waitForEncrypted(kPollSliceMs))
            return true;
        if (socket.state() == QAbstractSocket::UnconnectedState)
            return false;
    }
    socket.abort();
    return false;
}

QString formatSslErrors(const QSslSocket &socket) {
    QStringList parts;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QList<QSslError> errs = socket.sslHandshakeErrors();
#else
    const QList<QSslError> errs = socket.sslErrors();
#endif
    for (int i = 0; i < int(errs.size()); ++i) {
        const QString msg = errs.at(i).errorString().trimmed();
        if (!msg.isEmpty() && !parts.contains(msg))
            parts.append(msg);
    }
    const QString sockErr = socket.errorString().trimmed();
    if (parts.isEmpty() && !sockErr.isEmpty())
        parts.append(sockErr);
    return parts.join(QStringLiteral("; "));
}

bool applyTlsVersionFilter(QSslConfiguration &cfg, const QString &raw, QString *errorOut) {
    const QString v = raw.trimmed();
    if (v.isEmpty() || v == QLatin1String("TLSv1.2,TLSv1.3")) {
        cfg.setProtocol(QSsl::TlsV1_2OrLater);
        return true;
    }
    if (v == QLatin1String("TLSv1.2")) {
        cfg.setProtocol(QSsl::TlsV1_2);
        return true;
    }
    if (v == QLatin1String("TLSv1.3")) {
        cfg.setProtocol(QSsl::TlsV1_3);
        return true;
    }
    if (errorOut)
        *errorOut = trText(QStringLiteral("不支持的 TLS 版本配置：%1")).arg(v);
    return false;
}

QByteArray buildMySqlSslRequestPacket() {
    QByteArray pkt;
    pkt.reserve(36);
    pkt.append(char(0x20));
    pkt.append(char(0x00));
    pkt.append(char(0x00));
    pkt.append(char(0x01));
    pkt.append(char(kMySqlSslRequestFlags & 0xffu));
    pkt.append(char((kMySqlSslRequestFlags >> 8) & 0xffu));
    pkt.append(char((kMySqlSslRequestFlags >> 16) & 0xffu));
    pkt.append(char((kMySqlSslRequestFlags >> 24) & 0xffu));
    pkt.append(char(0x00));
    pkt.append(char(0x00));
    pkt.append(char(0x00));
    pkt.append(char(0x01));
    pkt.append(char(0x2d));
    pkt.append(QByteArray(23, char(0x00)));
    return pkt;
}

bool performMySqlStartTlsPreamble(QSslSocket &socket, int timeoutMs, const Cancellation &cancel, QString *errorOut) {
    if (!waitBytesAvailable(socket, 4, timeoutMs, cancel)) {
        if (errorOut)
            *errorOut = isCancelled(cancel)
                            ? QString{}
                            : trText(QStringLiteral("读取 MySQL 初始握手包头失败：%1")).arg(socket.errorString());
        return false;
    }
    const QByteArray hdr = socket.read(4);
    const quint32 payloadLen = quint32(uchar(hdr.at(0))) |
                               (quint32(uchar(hdr.at(1))) << 8) |
                               (quint32(uchar(hdr.at(2))) << 16);
    if (payloadLen < 20 || payloadLen > 65536) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("MySQL 初始握手包长度异常：%1")).arg(payloadLen);
        return false;
    }
    if (!waitBytesAvailable(socket, int(payloadLen), timeoutMs, cancel)) {
        if (errorOut)
            *errorOut = isCancelled(cancel)
                            ? QString{}
                            : trText(QStringLiteral("读取 MySQL 初始握手包体失败：%1")).arg(socket.errorString());
        return false;
    }
    const QByteArray payload = socket.read(int(payloadLen));
    if (uchar(payload.at(0)) == 0xff) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("MySQL 服务器返回错误，无法协商 SSL"));
        return false;
    }
    const int verEnd = payload.indexOf('\0', 1);
    const int capOffset = verEnd >= 0 ? (verEnd + 1 + 4 + 8 + 1) : -1;
    if (capOffset < 0 || capOffset + 2 > int(payload.size())) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("无法解析 MySQL 握手能力位"));
        return false;
    }
    const quint32 capLow = quint32(uchar(payload.at(capOffset))) |
                           (quint32(uchar(payload.at(capOffset + 1))) << 8);
    if ((capLow & kMySqlClientSsl) == 0) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("MySQL 服务器未启用 SSL（未通告 CLIENT_SSL 能力）"));
        return false;
    }
    const QByteArray sslReq = buildMySqlSslRequestPacket();
    if (socket.write(sslReq) != int(sslReq.size()) || !socket.waitForBytesWritten(timeoutMs)) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("发送 MySQL SSLRequest 失败：%1")).arg(socket.errorString());
        return false;
    }
    return true;
}

bool performPostgresStartTlsPreamble(QSslSocket &socket, int timeoutMs, const Cancellation &cancel, QString *errorOut) {
    static const char kPgSslReq[8] = {0x00, 0x00, 0x00, 0x08, 0x04, (char)0xd2, 0x16, 0x2f};
    if (socket.write(kPgSslReq, 8) != 8 || !socket.waitForBytesWritten(timeoutMs)) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("发送 PostgreSQL SSLRequest 失败：%1")).arg(socket.errorString());
        return false;
    }
    if (!waitBytesAvailable(socket, 1, timeoutMs, cancel)) {
        if (errorOut)
            *errorOut = isCancelled(cancel)
                            ? QString{}
                            : trText(QStringLiteral("等待 PostgreSQL SSL 协商响应超时：%1")).arg(socket.errorString());
        return false;
    }
    const QByteArray resp = socket.read(1);
    const char flag = resp.isEmpty() ? '\0' : resp.at(0);
    if (flag == 'S')
        return true;
    if (flag == 'N') {
        if (errorOut)
            *errorOut = trText(QStringLiteral("服务器拒绝 SSL/TLS 升级（返回 'N'），请检查服务端 SSL 配置"));
        return false;
    }
    if (errorOut)
        *errorOut = trText(QStringLiteral("PostgreSQL SSL 协商返回异常字节：0x%1"))
                        .arg(QString::number(uchar(flag), 16));
    return false;
}

QString formatPeerCertDetail(const QSslCertificate &cert) {
    if (cert.isNull())
        return {};
    const QString subject = certCommonName(cert, false);
    const QString issuer = certCommonName(cert, true);
    const QString notAfter = cert.expiryDate().toUTC().toString(QStringLiteral("yyyy-MM-dd"));
    QStringList lines;
    if (!subject.isEmpty())
        lines.append(trText(QStringLiteral("主题：%1")).arg(subject));
    if (!issuer.isEmpty())
        lines.append(trText(QStringLiteral("签发者：%1")).arg(issuer));
    if (!notAfter.isEmpty())
        lines.append(trText(QStringLiteral("有效期至：%1 UTC")).arg(notAfter));
    return lines.join(QLatin1Char('\n'));
}

void tryLoadTransportSecrets(ConnectionProfile &copy) {
    if (hasRememberedSecrets(copy) && !copy.secretsLoaded &&
        (copy.http.password.isEmpty() || copy.http.proxyPassword.isEmpty() ||
         copy.proxy.password.isEmpty())) {
        const bool origSaveDb = copy.savePassword;
        copy.savePassword = false;
        try {
            if (hasRememberedSecrets(copy))
                loadConnectionSecrets(copy);
        } catch (const std::exception &) {
        }
        copy.savePassword = origSaveDb;
    }
}

bool waitTcpConnected(QTcpSocket &socket, int timeoutMs, const Cancellation &cancel) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (isCancelled(cancel)) {
            socket.abort();
            return false;
        }
        if (socket.state() == QAbstractSocket::ConnectedState)
            return true;
        const int remaining = std::max(1, timeoutMs - int(timer.elapsed()));
        if (socket.waitForConnected(std::min(kPollSliceMs, remaining)))
            return true;
        if (socket.state() == QAbstractSocket::UnconnectedState &&
            socket.error() != QAbstractSocket::SocketTimeoutError) {
            return false;
        }
    }
    return socket.state() == QAbstractSocket::ConnectedState;
}

bool readExactBytes(QTcpSocket &socket, QByteArray &buffer, int count,
                    int timeoutMs, const Cancellation &cancel, QString *errorOut) {
    QElapsedTimer timer;
    timer.start();
    while (int(buffer.size()) < count) {
        if (isCancelled(cancel))
            return false;
        const int remaining = timeoutMs - int(timer.elapsed());
        if (remaining <= 0) {
            if (errorOut) *errorOut = trText(QStringLiteral("读取代理响应超时"));
            return false;
        }
        if (socket.bytesAvailable() > 0 || socket.waitForReadyRead(std::min(kPollSliceMs, remaining))) {
            buffer.append(socket.read(count - int(buffer.size())));
            continue;
        }
        if (socket.state() != QAbstractSocket::ConnectedState && socket.bytesAvailable() <= 0) {
            if (errorOut) *errorOut = trText(QStringLiteral("代理连接已断开"));
            return false;
        }
    }
    return true;
}

void parseTargetHostPort(const QString &rawUrlOrHost, int fallbackPort,
                         QString *hostOut, int *portOut) {
    if (hostOut) hostOut->clear();
    if (portOut) *portOut = 0;
    const QString trimmed = rawUrlOrHost.trimmed();
    if (trimmed.isEmpty())
        return;
    if (trimmed.contains(QStringLiteral("://"))) {
        const QUrl url(trimmed);
        if (!url.isValid() || url.host().trimmed().isEmpty())
            return;
        const QString scheme = url.scheme().toLower();
        int port = url.port(0);
        if (port <= 0) {
            if (scheme == QLatin1String("https")) port = 443;
            else if (scheme == QLatin1String("http")) port = 80;
        }
        if (hostOut) *hostOut = url.host().trimmed();
        if (portOut) *portOut = port;
        return;
    }
    if (fallbackPort > 0 && fallbackPort <= 65535) {
        if (hostOut) *hostOut = trimmed;
        if (portOut) *portOut = fallbackPort;
    }
}

TransportTestResult probeHttpProxy(const QString &proxyHost,
                                   int proxyPort,
                                   const QString &proxyUser,
                                   const QString &proxyPassword,
                                   const QString &targetHost,
                                   int targetPort,
                                   int timeoutMs,
                                   const Cancellation &cancel) {
    TransportTestResult out;
    QElapsedTimer timer;
    timer.start();

    if (proxyHost.trimmed().isEmpty()) {
        out.error = trText(QStringLiteral("请填写代理主机"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    if (proxyPort <= 0 || proxyPort > 65535) {
        out.error = trText(QStringLiteral("代理端口无效（需在 1–65535 之间）"));
        out.elapsedMs = timer.elapsed();
        return out;
    }

    QTcpSocket socket;
    socket.connectToHost(proxyHost.trimmed(), static_cast<quint16>(proxyPort));
    if (!waitTcpConnected(socket, timeoutMs, cancel)) {
        out.elapsedMs = timer.elapsed();
        if (isCancelled(cancel)) {
            out.cancelled = true;
            return out;
        }
        out.error = trText(QStringLiteral("无法连接 HTTP 代理 %1:%2：%3"))
                        .arg(proxyHost.trimmed()).arg(proxyPort).arg(socket.errorString());
        return out;
    }

    const QString cleanTarget = targetHost.trimmed();
    if (cleanTarget.isEmpty() || targetPort <= 0 || targetPort > 65535) {
        socket.disconnectFromHost();
        out.ok = true;
        out.elapsedMs = timer.elapsed();
        out.summary = trText(QStringLiteral("HTTP 代理端口可达（%1:%2） · %3 ms"))
                          .arg(proxyHost.trimmed()).arg(proxyPort).arg(out.elapsedMs);
        out.detail = trText(QStringLiteral("未填写目标地址，已完成代理端口连通性检查。"));
        return out;
    }

    const QString authority = cleanTarget.contains(QLatin1Char(':'))
                                  ? QStringLiteral("[%1]:%2").arg(cleanTarget).arg(targetPort)
                                  : QStringLiteral("%1:%2").arg(cleanTarget).arg(targetPort);
    QByteArray req = QByteArrayLiteral("CONNECT ") + authority.toUtf8() +
                     QByteArrayLiteral(" HTTP/1.1\r\nHost: ") + authority.toUtf8() +
                     QByteArrayLiteral("\r\n");
    if (!proxyUser.isEmpty() || !proxyPassword.isEmpty()) {
        const QByteArray creds = (proxyUser + QLatin1Char(':') + proxyPassword).toUtf8().toBase64();
        req += QByteArrayLiteral("Proxy-Authorization: Basic ") + creds + QByteArrayLiteral("\r\n");
    }
    req += QByteArrayLiteral("\r\n");
    socket.write(req);
    socket.flush();

    constexpr int kMaxHeaderBytes = 16 * 1024;
    QByteArray header;
    QElapsedTimer readTimer;
    readTimer.start();
    const int remainBudget = std::max(500, timeoutMs - int(timer.elapsed()));
    while (int(header.size()) < kMaxHeaderBytes && !header.contains("\r\n\r\n") &&
           !header.contains("\n\n")) {
        if (isCancelled(cancel)) {
            socket.abort();
            out.cancelled = true;
            out.elapsedMs = timer.elapsed();
            return out;
        }
        const int left = remainBudget - int(readTimer.elapsed());
        if (left <= 0) {
            socket.abort();
            out.error = trText(QStringLiteral("等待 HTTP 代理响应超时"));
            out.elapsedMs = timer.elapsed();
            return out;
        }
        if (socket.bytesAvailable() > 0 || socket.waitForReadyRead(std::min(kPollSliceMs, left))) {
            header.append(socket.read(kMaxHeaderBytes - int(header.size())));
            continue;
        }
        if (socket.state() != QAbstractSocket::ConnectedState && socket.bytesAvailable() <= 0)
            break;
    }
    socket.disconnectFromHost();

    const int lineEnd = header.indexOf('\n');
    const QString statusLine = QString::fromLatin1(
        (lineEnd >= 0 ? header.left(lineEnd) : header).trimmed());
    static const QRegularExpression statusRe(QStringLiteral("^HTTP/\\d+\\.\\d+\\s+(\\d{3})"));
    const QRegularExpressionMatch m = statusRe.match(statusLine);
    out.elapsedMs = timer.elapsed();
    if (!m.hasMatch()) {
        out.error = statusLine.isEmpty()
                        ? trText(QStringLiteral("HTTP 代理未返回有效响应"))
                        : trText(QStringLiteral("HTTP 代理返回异常响应：%1")).arg(statusLine);
        return out;
    }
    const int status = m.captured(1).toInt();
    if (status >= 200 && status < 300) {
        out.ok = true;
        out.summary = trText(QStringLiteral("HTTP 代理可用（CONNECT %1:%2） · %3 ms"))
                          .arg(cleanTarget).arg(targetPort).arg(out.elapsedMs);
        out.detail = statusLine;
        return out;
    }
    if (status == 407) {
        out.error = trText(QStringLiteral("HTTP 代理认证失败（HTTP 407），请检查代理用户名与密码"));
        out.detail = statusLine;
        return out;
    }
    out.error = trText(QStringLiteral("HTTP 代理拒绝转发目标 %1:%2（HTTP %3）"))
                    .arg(cleanTarget).arg(targetPort).arg(status);
    out.detail = statusLine;
    return out;
}

TransportTestResult probeSocks5Proxy(const QString &proxyHost,
                                     int proxyPort,
                                     const QString &proxyUser,
                                     const QString &proxyPassword,
                                     const QString &targetHost,
                                     int targetPort,
                                     int timeoutMs,
                                     const Cancellation &cancel) {
    TransportTestResult out;
    QElapsedTimer timer;
    timer.start();

    if (proxyHost.trimmed().isEmpty()) {
        out.error = trText(QStringLiteral("请填写代理主机"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    if (proxyPort <= 0 || proxyPort > 65535) {
        out.error = trText(QStringLiteral("代理端口无效（需在 1–65535 之间）"));
        out.elapsedMs = timer.elapsed();
        return out;
    }

    QTcpSocket socket;
    socket.connectToHost(proxyHost.trimmed(), static_cast<quint16>(proxyPort));
    if (!waitTcpConnected(socket, timeoutMs, cancel)) {
        out.elapsedMs = timer.elapsed();
        if (isCancelled(cancel)) {
            out.cancelled = true;
            return out;
        }
        out.error = trText(QStringLiteral("无法连接 SOCKS5 代理 %1:%2：%3"))
                        .arg(proxyHost.trimmed()).arg(proxyPort).arg(socket.errorString());
        return out;
    }

    const bool hasCreds = !proxyUser.isEmpty() || !proxyPassword.isEmpty();
    QByteArray greeting;
    if (hasCreds) {
        greeting.append(char(0x05));
        greeting.append(char(0x02));
        greeting.append(char(0x00));
        greeting.append(char(0x02));
    } else {
        greeting.append(char(0x05));
        greeting.append(char(0x01));
        greeting.append(char(0x00));
    }
    socket.write(greeting);
    socket.flush();

    QByteArray methodReply;
    QString readErr;
    const auto remainingMs = [&]() { return std::max(500, timeoutMs - int(timer.elapsed())); };
    if (!readExactBytes(socket, methodReply, 2, remainingMs(), cancel, &readErr)) {
        socket.abort();
        out.elapsedMs = timer.elapsed();
        if (isCancelled(cancel)) out.cancelled = true;
        else out.error = readErr.isEmpty() ? trText(QStringLiteral("读取 SOCKS5 握手响应失败")) : readErr;
        return out;
    }
    if (static_cast<unsigned char>(methodReply.at(0)) != 0x05) {
        socket.abort();
        out.error = trText(QStringLiteral("目标服务未返回有效的 SOCKS5 握手响应"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    const unsigned char chosen = static_cast<unsigned char>(methodReply.at(1));
    if (chosen == 0xFF) {
        socket.abort();
        out.error = trText(QStringLiteral("SOCKS5 代理拒绝认证方式，请检查是否需要用户名与密码"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    if (chosen == 0x02) {
        const QByteArray userBytes = proxyUser.toUtf8();
        const QByteArray passBytes = proxyPassword.toUtf8();
        if (int(userBytes.size()) > 255 || int(passBytes.size()) > 255) {
            socket.abort();
            out.error = trText(QStringLiteral("SOCKS5 用户名或密码超过长度上限（255 字节）"));
            out.elapsedMs = timer.elapsed();
            return out;
        }
        QByteArray auth;
        auth.append(char(0x01));
        auth.append(char(static_cast<unsigned char>(int(userBytes.size()))));
        auth.append(userBytes);
        auth.append(char(static_cast<unsigned char>(int(passBytes.size()))));
        auth.append(passBytes);
        socket.write(auth);
        socket.flush();

        QByteArray authReply;
        if (!readExactBytes(socket, authReply, 2, remainingMs(), cancel, &readErr)) {
            socket.abort();
            out.elapsedMs = timer.elapsed();
            if (isCancelled(cancel)) out.cancelled = true;
            else out.error = readErr;
            return out;
        }
        if (static_cast<unsigned char>(authReply.at(1)) != 0x00) {
            socket.abort();
            out.error = trText(QStringLiteral("SOCKS5 代理认证失败"));
            out.elapsedMs = timer.elapsed();
            return out;
        }
    } else if (chosen != 0x00) {
        socket.abort();
        out.error = trText(QStringLiteral("SOCKS5 代理要求不支持的认证方式（0x%1）"))
                        .arg(QString::number(chosen, 16).toUpper());
        out.elapsedMs = timer.elapsed();
        return out;
    }

    const QString cleanTarget = targetHost.trimmed();
    const QByteArray domainBytes = cleanTarget.toUtf8();
    if (cleanTarget.isEmpty() || targetPort <= 0 || targetPort > 65535 || int(domainBytes.size()) > 255) {
        socket.disconnectFromHost();
        out.ok = true;
        out.elapsedMs = timer.elapsed();
        out.summary = trText(QStringLiteral("SOCKS5 代理握手成功（%1:%2） · %3 ms"))
                          .arg(proxyHost.trimmed()).arg(proxyPort).arg(out.elapsedMs);
        out.detail = trText(QStringLiteral("未填写目标地址，已完成 SOCKS5 握手与认证检查。"));
        return out;
    }

    QByteArray connectReq;
    connectReq.append(char(0x05));
    connectReq.append(char(0x01));
    connectReq.append(char(0x00));
    connectReq.append(char(0x03));
    connectReq.append(char(static_cast<unsigned char>(int(domainBytes.size()))));
    connectReq.append(domainBytes);
    connectReq.append(char(static_cast<unsigned char>((targetPort >> 8) & 0xFF)));
    connectReq.append(char(static_cast<unsigned char>(targetPort & 0xFF)));
    socket.write(connectReq);
    socket.flush();

    QByteArray connectReply;
    if (!readExactBytes(socket, connectReply, 4, remainingMs(), cancel, &readErr)) {
        socket.abort();
        out.elapsedMs = timer.elapsed();
        if (isCancelled(cancel)) out.cancelled = true;
        else out.error = readErr;
        return out;
    }
    socket.disconnectFromHost();

    out.elapsedMs = timer.elapsed();
    if (static_cast<unsigned char>(connectReply.at(0)) != 0x05) {
        out.error = trText(QStringLiteral("SOCKS5 代理返回异常响应"));
        return out;
    }
    const unsigned char rep = static_cast<unsigned char>(connectReply.at(1));
    if (rep != 0x00) {
        out.error = trText(QStringLiteral("SOCKS5 代理连接目标 %1:%2 失败（错误码 0x%3）"))
                        .arg(cleanTarget).arg(targetPort)
                        .arg(QString::number(rep, 16).rightJustified(2, QLatin1Char('0')).toUpper());
        return out;
    }
    out.ok = true;
    out.summary = trText(QStringLiteral("SOCKS5 代理可用（%1:%2） · %3 ms"))
                      .arg(cleanTarget).arg(targetPort).arg(out.elapsedMs);
    return out;
}

} // namespace

TlsProbeMode resolveTlsProbeMode(const ConnectionProfile &profile) {
    const DatabaseKind kind = profile.driver;
    if (profile.http.enabled)
        return TlsProbeMode::LocalPreflightOnly;
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind))
        return TlsProbeMode::MySqlStartTls;
    if (usesPostgresCompatibleSql(kind))
        return TlsProbeMode::PostgresStartTls;
    switch (kind) {
    case DatabaseKind::Unknown:
    case DatabaseKind::SQLite:
    case DatabaseKind::DuckDb:
    case DatabaseKind::Access:
    case DatabaseKind::Ssh:
    case DatabaseKind::SerialPort:
    case DatabaseKind::Oracle:
    case DatabaseKind::Dameng:
    case DatabaseKind::Db2:
    case DatabaseKind::Firebird:
    case DatabaseKind::SQLServer:
    case DatabaseKind::H2:
    case DatabaseKind::H2Legacy:
    case DatabaseKind::HsqlDb:
    case DatabaseKind::Derby:
    case DatabaseKind::OceanBaseOracle:
        return TlsProbeMode::LocalPreflightOnly;
    default:
        break;
    }
    return TlsProbeMode::DirectTls;
}

SslLocalCheckResult inspectLocalSslConfiguration(const ConnectionProfile &profile) {
    SslLocalCheckResult res;
    QSslConfiguration dummy;
    if (!applyTlsVersionFilter(dummy, profile.ssl.tlsVersions, &res.error)) {
        res.ok = false;
        return res;
    }

    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QString caPath = profile.ssl.caFile.trimmed();
    if (!caPath.isEmpty()) {
        const QByteArray bytes = readBoundedFile(caPath, trText(QStringLiteral("CA 证书")), &res.error);
        if (!res.error.isEmpty()) {
            res.ok = false;
            return res;
        }
        const QList<QSslCertificate> certs = loadCertsFromData(bytes);
        if (certs.isEmpty()) {
            res.ok = false;
            res.error = trText(QStringLiteral("CA 证书格式无效（需要 PEM 或 DER）：%1")).arg(caPath);
            return res;
        }
        res.details.append(trText(QStringLiteral("CA 证书：%1 张")).arg(int(certs.size())));
        for (int i = 0; i < int(certs.size()); ++i) {
            if (certs.at(i).expiryDate().isValid() && certs.at(i).expiryDate() < now)
                res.warnings.append(trText(QStringLiteral("CA 证书已过期：%1")).arg(certCommonName(certs.at(i), false)));
        }
    }

    const QString certPath = profile.ssl.certificateFile.trimmed();
    const QString keyPath = profile.ssl.keyFile.trimmed();
    if (certPath.isEmpty() != keyPath.isEmpty()) {
        res.ok = false;
        res.error = trText(QStringLiteral("客户端证书与客户端私钥必须同时填写"));
        return res;
    }
    if (!certPath.isEmpty() && !keyPath.isEmpty()) {
        const QByteArray certBytes = readBoundedFile(certPath, trText(QStringLiteral("客户端证书")), &res.error);
        if (!res.error.isEmpty()) {
            res.ok = false;
            return res;
        }
        const QList<QSslCertificate> clientCerts = loadCertsFromData(certBytes);
        if (clientCerts.isEmpty()) {
            res.ok = false;
            res.error = trText(QStringLiteral("客户端证书格式无效（需要 PEM 或 DER）：%1")).arg(certPath);
            return res;
        }
        const QByteArray keyBytes = readBoundedFile(keyPath, trText(QStringLiteral("客户端私钥")), &res.error);
        if (!res.error.isEmpty()) {
            res.ok = false;
            return res;
        }
        const QSslKey clientKey = loadPrivateKeyFromData(keyBytes);
        if (clientKey.isNull()) {
            res.ok = false;
            res.error = trText(QStringLiteral("客户端私钥格式无效或已加密（仅支持无密码 PEM/DER）：%1")).arg(keyPath);
            return res;
        }
        const QSslCertificate &leaf = clientCerts.at(0);
        if (leaf.publicKey().toDer() != clientKey.toDer()) {
            const QSslKey pubFromCert = leaf.publicKey();
            if (!pubFromCert.isNull() && pubFromCert.algorithm() != clientKey.algorithm()) {
                res.ok = false;
                res.error = trText(QStringLiteral("客户端证书与私钥算法不匹配"));
                return res;
            }
        }
        if (leaf.expiryDate().isValid() && leaf.expiryDate() < now)
            res.warnings.append(trText(QStringLiteral("客户端证书已过期：%1")).arg(certCommonName(leaf, false)));
        const QString peerDetail = formatPeerCertDetail(leaf);
        if (!peerDetail.isEmpty())
            res.details.append(peerDetail);
    }

    if (profile.driver == DatabaseKind::Dameng && !profile.ssl.damengKeystoreDirectory.trimmed().isEmpty()) {
        const QString dir = profile.ssl.damengKeystoreDirectory.trimmed();
        if (!QDir(dir).exists()) {
            res.ok = false;
            res.error = trText(QStringLiteral("达梦证书目录不存在：%1")).arg(dir);
            return res;
        }
        res.details.append(trText(QStringLiteral("达梦证书目录校验通过")));
    }

    if (profile.driver == DatabaseKind::Oracle && !profile.ssl.walletDirectory.trimmed().isEmpty()) {
        const QString dir = profile.ssl.walletDirectory.trimmed();
        if (!QDir(dir).exists()) {
            res.ok = false;
            res.error = trText(QStringLiteral("Oracle 钱包目录不存在：%1")).arg(dir);
            return res;
        }
        res.details.append(trText(QStringLiteral("Oracle 钱包目录校验通过")));
    }

    res.summary = res.warnings.isEmpty()
                      ? trText(QStringLiteral("SSL 本地证书与配置检查通过"))
                      : trText(QStringLiteral("SSL 本地配置检查通过（含告警）"));
    return res;
}

TransportTestResult testSshTransport(const ConnectionProfile &profile,
                                     const Cancellation &cancel,
                                     bool probeTargetEndpoint) {
    TransportTestResult out;
    QElapsedTimer timer;
    timer.start();

    if (!sshAvailable()) {
        out.error = trText(QStringLiteral("当前构建未启用 SSH 组件"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    if (profile.driver != DatabaseKind::Ssh && !profile.ssh.enabled) {
        out.error = trText(QStringLiteral("请先勾选“使用 SSH 隧道”"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    if (profile.ssh.host.trimmed().isEmpty()) {
        out.error = trText(QStringLiteral("请填写 SSH 主机"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    if (profile.ssh.user.trimmed().isEmpty()) {
        out.error = trText(QStringLiteral("请填写 SSH 用户名"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    if (isCancelled(cancel)) {
        out.cancelled = true;
        out.elapsedMs = timer.elapsed();
        return out;
    }

    ConnectionProfile copy = profile;
    try {
        tryLoadSshSecrets(copy);
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
        out.elapsedMs = timer.elapsed();
        return out;
    }

    try {
        ConnectionProfile sshOnly = copy;
        sshOnly.driver = DatabaseKind::Ssh;
        sshOnly.ssh.enabled = true;
        std::unique_ptr<SshSession> session = openSshSession(sshOnly, cancel);
        const QString banner = session ? session->serverBanner().trimmed() : QString{};
        session.reset();

        if (isCancelled(cancel)) {
            out.cancelled = true;
            out.elapsedMs = timer.elapsed();
            return out;
        }

        const bool shouldProbeTarget = probeTargetEndpoint &&
                                       profile.driver != DatabaseKind::Ssh &&
                                       !copy.host.trimmed().isEmpty() &&
                                       copy.port > 0;
        if (shouldProbeTarget) {
            std::unique_ptr<SshTunnel> tunnel = openSshTunnel(copy, 0);
            QTcpSocket tcp;
            tcp.connectToHost(QStringLiteral("127.0.0.1"), quint16(tunnel->port()));
            const int timeoutMs = std::clamp(copy.advanced.connectTimeout, 2, 10) * 1000;
            if (!waitTcpConnected(tcp, timeoutMs, cancel)) {
                out.elapsedMs = timer.elapsed();
                if (isCancelled(cancel)) {
                    out.cancelled = true;
                    return out;
                }
                const QString bannerText = banner.isEmpty() ? QStringLiteral("SSH") : banner;
                out.error = trText(QStringLiteral("SSH 认证成功（%1），但经隧道转发至目标 %2:%3 失败：%4"))
                                .arg(bannerText, copy.host.trimmed())
                                .arg(copy.port)
                                .arg(tcp.errorString());
                return out;
            }
            tcp.disconnectFromHost();
            tunnel.reset();
            out.ok = true;
            out.elapsedMs = timer.elapsed();
            const QString bannerText = banner.isEmpty() ? QStringLiteral("SSH") : banner;
            out.summary = trText(QStringLiteral("SSH 连接成功（含目标 %1:%2 转发可达）· %3 · %4 ms"))
                              .arg(copy.host.trimmed())
                              .arg(copy.port)
                              .arg(bannerText)
                              .arg(out.elapsedMs);
            out.detail = bannerText;
            return out;
        }

        out.ok = true;
        out.elapsedMs = timer.elapsed();
        const QString bannerText = banner.isEmpty() ? QStringLiteral("SSH") : banner;
        out.summary = trText(QStringLiteral("SSH 连接成功 · %1 · %2 ms"))
                          .arg(bannerText)
                          .arg(out.elapsedMs);
        out.detail = bannerText;
        return out;
    } catch (const SshHostKeyError &e) {
        out.sshHostKey = e.publicKey;
        out.sshFingerprint = e.fingerprint;
        out.sshHostKeyMismatch = e.mismatch;
        out.sshHostKeyHop = e.hop;
        out.error = QString::fromUtf8(e.what());
        out.elapsedMs = timer.elapsed();
        return out;
    } catch (const std::exception &e) {
        out.cancelled = isCancelled(cancel);
        out.error = QString::fromUtf8(e.what());
        out.elapsedMs = timer.elapsed();
        return out;
    }
}

TransportTestResult testSslTransport(const ConnectionProfile &profile,
                                     const Cancellation &cancel) {
    TransportTestResult out;
    QElapsedTimer timer;
    timer.start();

    if (!profile.tls) {
        out.error = trText(QStringLiteral("请先勾选“使用 SSL”"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    ConnectionProfile copy = profile;
    try {
        if (!copy.ssl.keystoreSecretUri.trimmed().isEmpty() && copy.ssl.damengKeystorePassword.isEmpty()) {
            if (hasRememberedSecrets(copy) && !copy.secretsLoaded &&
                copy.secretReference.saveVaultAuthSecret && copy.secretReference.vaultAuthSecret.isEmpty()) {
                const bool origSaveDb = copy.savePassword;
                copy.savePassword = false;
                try { loadConnectionSecrets(copy); } catch (const std::exception &) {}
                copy.savePassword = origSaveDb;
            }
            resolveTransportExternalSecrets(copy, cancel);
        }
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
        out.elapsedMs = timer.elapsed();
        return out;
    }
    const SslLocalCheckResult local = inspectLocalSslConfiguration(copy);
    if (!local.ok) {
        out.error = local.error;
        out.elapsedMs = timer.elapsed();
        return out;
    }

    const TlsProbeMode mode = resolveTlsProbeMode(copy);
    if (mode == TlsProbeMode::LocalPreflightOnly) {
        out.ok = true;
        out.elapsedMs = timer.elapsed();
        out.summary = trText(QStringLiteral("%1 · %2 ms")).arg(local.summary).arg(out.elapsedMs);
        QStringList notes = local.details;
        notes.append(local.warnings);
        notes.append(trText(QStringLiteral("当前驱动使用专有客户端或隧道协议，完整 TLS 握手请点击底部“测试连接”验证。")));
        out.detail = notes.join(QLatin1Char('\n'));
        return out;
    }

    if (copy.host.trimmed().isEmpty() || copy.port <= 0) {
        out.error = trText(QStringLiteral("请先在“常规”页面填写有效的数据库主机与端口"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    if (!QSslSocket::supportsSsl()) {
        out.error = trText(QStringLiteral("当前运行时缺少 TLS/SSL 支持库"));
        out.elapsedMs = timer.elapsed();
        return out;
    }

    const int timeoutMs = clampedTimeoutMs(copy);
    std::unique_ptr<SshTunnel> tunnel;
    QString connectHost = copy.host.trimmed();
    int connectPort = copy.port;
    const QString verifyHost = !copy.ssl.serverName.trimmed().isEmpty()
                                   ? copy.ssl.serverName.trimmed()
                                   : copy.host.trimmed();

    try {
        if (copy.ssh.enabled) {
            if (!sshAvailable()) {
                out.error = trText(QStringLiteral("当前构建未启用 SSH 组件"));
                out.elapsedMs = timer.elapsed();
                return out;
            }
            tryLoadSshSecrets(copy);
            tunnel = openSshTunnel(copy, 0);
            connectHost = QStringLiteral("127.0.0.1");
            connectPort = tunnel->port();
        }
    } catch (const SshHostKeyError &e) {
        out.sshHostKey = e.publicKey;
        out.sshFingerprint = e.fingerprint;
        out.sshHostKeyMismatch = e.mismatch;
        out.sshHostKeyHop = e.hop;
        out.error = QString::fromUtf8(e.what());
        out.elapsedMs = timer.elapsed();
        return out;
    } catch (const std::exception &e) {
        out.cancelled = isCancelled(cancel);
        out.error = trText(QStringLiteral("建立 SSH 隧道失败：%1")).arg(QString::fromUtf8(e.what()));
        out.elapsedMs = timer.elapsed();
        return out;
    }

    if (isCancelled(cancel)) {
        out.cancelled = true;
        out.elapsedMs = timer.elapsed();
        return out;
    }

    QSslSocket socket;
    QSslConfiguration sslCfg = QSslConfiguration::defaultConfiguration();
    QString verErr;
    if (!applyTlsVersionFilter(sslCfg, copy.ssl.tlsVersions, &verErr)) {
        out.error = verErr;
        out.elapsedMs = timer.elapsed();
        return out;
    }
    const QString caPath = copy.ssl.caFile.trimmed();
    if (!caPath.isEmpty()) {
        QString readErr;
        const QByteArray bytes = readBoundedFile(caPath, trText(QStringLiteral("CA 证书")), &readErr);
        const QList<QSslCertificate> caCerts = loadCertsFromData(bytes);
        if (!caCerts.isEmpty())
            sslCfg.setCaCertificates(caCerts);
    }
    const QString certPath = copy.ssl.certificateFile.trimmed();
    const QString keyPath = copy.ssl.keyFile.trimmed();
    if (!certPath.isEmpty() && !keyPath.isEmpty()) {
        QString readErr;
        const QList<QSslCertificate> clientCerts = loadCertsFromData(
            readBoundedFile(certPath, trText(QStringLiteral("客户端证书")), &readErr));
        const QSslKey clientKey = loadPrivateKeyFromData(
            readBoundedFile(keyPath, trText(QStringLiteral("客户端私钥")), &readErr));
        if (!clientCerts.isEmpty() && !clientKey.isNull()) {
            sslCfg.setLocalCertificateChain(clientCerts);
            sslCfg.setPrivateKey(clientKey);
        }
    }
    if (copy.ssl.verification == SslVerification::Encryption) {
        sslCfg.setPeerVerifyMode(QSslSocket::VerifyNone);
    } else {
        sslCfg.setPeerVerifyMode(QSslSocket::VerifyPeer);
    }
    socket.setSslConfiguration(sslCfg);
    if (!verifyHost.isEmpty())
        socket.setPeerVerifyName(verifyHost);

    if (copy.ssl.verification == SslVerification::CertificateAuthority) {
        QObject::connect(&socket, QOverload<const QList<QSslError> &>::of(&QSslSocket::sslErrors),
                         &socket, [&socket](const QList<QSslError> &errors) {
            QList<QSslError> ignorable;
            for (int i = 0; i < int(errors.size()); ++i) {
                if (errors.at(i).error() == QSslError::HostNameMismatch)
                    ignorable.append(errors.at(i));
            }
            if (int(ignorable.size()) == int(errors.size()) && !ignorable.isEmpty())
                socket.ignoreSslErrors(ignorable);
        });
    }

    socket.connectToHost(connectHost, quint16(connectPort));
    if (!waitTcpConnected(socket, timeoutMs, cancel)) {
        out.elapsedMs = timer.elapsed();
        if (isCancelled(cancel)) {
            out.cancelled = true;
            return out;
        }
        out.error = trText(QStringLiteral("TCP 连接 %1:%2 失败：%3"))
                        .arg(copy.host.trimmed())
                        .arg(copy.port)
                        .arg(socket.errorString());
        return out;
    }

    QString preambleErr;
    bool preambleOk = true;
    if (mode == TlsProbeMode::MySqlStartTls)
        preambleOk = performMySqlStartTlsPreamble(socket, timeoutMs, cancel, &preambleErr);
    else if (mode == TlsProbeMode::PostgresStartTls)
        preambleOk = performPostgresStartTlsPreamble(socket, timeoutMs, cancel, &preambleErr);

    if (!preambleOk) {
        out.elapsedMs = timer.elapsed();
        if (isCancelled(cancel))
            out.cancelled = true;
        else
            out.error = preambleErr;
        return out;
    }

    socket.startClientEncryption();
    if (!waitSslEncrypted(socket, timeoutMs, cancel)) {
        out.elapsedMs = timer.elapsed();
        if (isCancelled(cancel)) {
            out.cancelled = true;
            return out;
        }
        const QString err = formatSslErrors(socket);
        out.error = trText(QStringLiteral("SSL/TLS 握手失败：%1")).arg(err.isEmpty() ? socket.errorString() : err);
        return out;
    }

    const QString proto = protocolDisplayName(socket.sessionProtocol());
    const QString cipher = socket.sessionCipher().name().trimmed();
    const QString viaSsh = tunnel ? trText(QStringLiteral("（经 SSH 隧道）")) : QString{};
    out.ok = true;
    out.elapsedMs = timer.elapsed();
    out.summary = trText(QStringLiteral("SSL 握手成功%1 · %2 · %3 · %4 ms"))
                      .arg(viaSsh, proto, cipher.isEmpty() ? QStringLiteral("default") : cipher)
                      .arg(out.elapsedMs);

    QStringList detailLines = local.details;
    const QString peerInfo = formatPeerCertDetail(socket.peerCertificate());
    if (!peerInfo.isEmpty())
        detailLines.append(peerInfo);
    detailLines.append(local.warnings);
    out.detail = detailLines.join(QLatin1Char('\n'));

    socket.disconnectFromHost();
    return out;
}

TransportTestResult testHttpTunnelTransport(const ConnectionProfile &profile,
                                            const Cancellation &cancel) {
    TransportTestResult out;
    QElapsedTimer timer;
    timer.start();

    if (!profile.http.enabled) {
        out.error = trText(QStringLiteral("请先勾选“使用 HTTP 隧道”"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    const QUrl url(profile.http.url.trimmed());
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")) ||
        url.host().trimmed().isEmpty()) {
        out.error = trText(QStringLiteral("请填写有效的 HTTP/HTTPS 隧道网址"));
        out.elapsedMs = timer.elapsed();
        return out;
    }
    if (profile.http.proxyEnabled) {
        if (profile.http.proxyHost.trimmed().isEmpty()) {
            out.error = trText(QStringLiteral("已启用 HTTP 代理，请填写代理主机"));
            out.elapsedMs = timer.elapsed();
            return out;
        }
        if (profile.http.proxyPort <= 0 || profile.http.proxyPort > 65535) {
            out.error = trText(QStringLiteral("HTTP 代理端口无效（需在 1–65535 之间）"));
            out.elapsedMs = timer.elapsed();
            return out;
        }
    }
    if (isCancelled(cancel)) {
        out.cancelled = true;
        out.elapsedMs = timer.elapsed();
        return out;
    }

    ConnectionProfile copy = profile;
    tryLoadTransportSecrets(copy);

    QNetworkAccessManager manager;
    if (copy.http.proxyEnabled) {
        QNetworkProxy proxy(QNetworkProxy::HttpProxy, copy.http.proxyHost.trimmed(),
                            static_cast<quint16>(copy.http.proxyPort),
                            copy.http.proxyUser, copy.http.proxyPassword);
        manager.setProxy(proxy);
    } else {
        manager.setProxy(QNetworkProxy::NoProxy);
    }

    const int timeoutMs = std::min(15000, effectiveHttpTunnelTimeoutMs(copy, 10, 15));
    const QString legacyProto = previousProductName().toLower() + QStringLiteral("-1");
    QString protocol = QStringLiteral("quesail-1");

    for (int attempt = 0; attempt < 2; ++attempt) {
        QJsonObject body;
        body.insert(QStringLiteral("protocol"), protocol);
        body.insert(QStringLiteral("operation"), QStringLiteral("version"));
        QJsonObject conn;
        conn.insert(QStringLiteral("kind"), databaseKindKey(copy.driver));
        conn.insert(QStringLiteral("host"), copy.host);
        conn.insert(QStringLiteral("port"), copy.port);
        conn.insert(QStringLiteral("database"), copy.database);
        conn.insert(QStringLiteral("user"), copy.user);
        conn.insert(QStringLiteral("password"), copy.password);
        conn.insert(QStringLiteral("readOnly"), copy.readOnly);
        body.insert(QStringLiteral("connection"), conn);

        QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
        QNetworkRequest request(url);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "application/json");
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
        if (copy.http.authentication) {
            const QByteArray creds = (copy.http.user + QLatin1Char(':') + copy.http.password).toUtf8().toBase64();
            request.setRawHeader("Authorization", QByteArrayLiteral("Basic ") + creds);
        }

        QNetworkReply *reply = manager.post(request, payload);
        payload.fill('\0');

        QEventLoop loop;
        QTimer poll;
        QTimer timeout;
        poll.setInterval(20);
        timeout.setSingleShot(true);
        QByteArray response;
        bool oversized = false;
        bool timedOut = false;

        QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
            response.append(reply->readAll());
            if (int(response.size()) > 1024 * 1024) {
                oversized = true;
                reply->abort();
            }
        });
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (isCancelled(cancel))
                reply->abort();
        });
        QObject::connect(&timeout, &QTimer::timeout, &loop, [&] {
            timedOut = true;
            reply->abort();
        });
        poll.start();
        timeout.start(timeoutMs);
        if (!reply->isFinished())
            loop.exec();
        response.append(reply->readAll());
        const auto netErr = reply->error();
        const QString netErrText = reply->errorString();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        delete reply;

        out.elapsedMs = timer.elapsed();
        if (isCancelled(cancel)) {
            out.cancelled = true;
            return out;
        }
        if (timedOut) {
            out.error = trText(QStringLiteral("HTTP 隧道请求超时"));
            return out;
        }
        if (oversized) {
            out.error = trText(QStringLiteral("HTTP 隧道响应超出上限"));
            return out;
        }

        QJsonParseError parseErr;
        const QJsonDocument doc = QJsonDocument::fromJson(response, &parseErr);
        const QJsonObject obj = (parseErr.error == QJsonParseError::NoError && doc.isObject())
                                    ? doc.object()
                                    : QJsonObject{};
        if (attempt == 0 && status == 400 && protocol != legacyProto &&
            obj.value(QStringLiteral("protocol")).toString() == legacyProto &&
            obj.value(QStringLiteral("error")).toString() == QLatin1String("Unsupported bridge protocol")) {
            protocol = legacyProto;
            continue;
        }

        if (status == 401 || status == 403) {
            out.error = trText(QStringLiteral("HTTP 隧道认证失败（HTTP %1）")).arg(status);
            if (!obj.value(QStringLiteral("error")).toString().isEmpty())
                out.detail = obj.value(QStringLiteral("error")).toString();
            return out;
        }
        if (status == 503) {
            out.error = trText(QStringLiteral("HTTP 隧道服务端未配置认证环境变量（HTTP 503）"));
            if (!obj.value(QStringLiteral("error")).toString().isEmpty())
                out.detail = obj.value(QStringLiteral("error")).toString();
            return out;
        }
        const QString bridgeErr = obj.value(QStringLiteral("error")).toString();
        if (!bridgeErr.isEmpty()) {
            out.error = bridgeErr;
            return out;
        }
        if (netErr != QNetworkReply::NoError) {
            out.error = trText(QStringLiteral("HTTP 隧道失败：%1")).arg(netErrText);
            return out;
        }
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
            out.error = trText(QStringLiteral("隧道未返回有效的 Quesail JSON 响应（HTTP %1）")).arg(status);
            return out;
        }
        if (obj.value(QStringLiteral("protocol")).toString() != protocol) {
            out.error = trText(QStringLiteral("服务器脚本与 Quesail 隧道协议不兼容"));
            return out;
        }

        const QString version = obj.value(QStringLiteral("version")).toString().trimmed();
        out.ok = true;
        out.summary = version.isEmpty()
                          ? trText(QStringLiteral("HTTP 隧道连接成功 · %1 ms")).arg(out.elapsedMs)
                          : trText(QStringLiteral("HTTP 隧道连接成功（%1） · %2 ms")).arg(version).arg(out.elapsedMs);
        return out;
    }
    return out;
}

TransportTestResult testHttpTunnelProxyTransport(const ConnectionProfile &profile,
                                                 const Cancellation &cancel) {
    ConnectionProfile copy = profile;
    tryLoadTransportSecrets(copy);
    QString targetHost;
    int targetPort = 0;
    parseTargetHostPort(copy.http.url, 0, &targetHost, &targetPort);
    return probeHttpProxy(copy.http.proxyHost, copy.http.proxyPort,
                          copy.http.proxyUser, copy.http.proxyPassword,
                          targetHost, targetPort, clampedTimeoutMs(copy), cancel);
}

TransportTestResult testNetworkProxyTransport(const ConnectionProfile &profile,
                                              const Cancellation &cancel) {
    if (profile.proxy.type == ConnectionProxyType::None) {
        TransportTestResult out;
        out.error = trText(QStringLiteral("请先选择代理类型"));
        return out;
    }
    ConnectionProfile copy = profile;
    tryLoadTransportSecrets(copy);
    QString targetHost;
    int targetPort = 0;
    parseTargetHostPort(copy.host, copy.port, &targetHost, &targetPort);
    if (copy.proxy.type == ConnectionProxyType::Socks5) {
        return probeSocks5Proxy(copy.proxy.host, copy.proxy.port,
                                copy.proxy.user, copy.proxy.password,
                                targetHost, targetPort, clampedTimeoutMs(copy), cancel);
    }
    return probeHttpProxy(copy.proxy.host, copy.proxy.port,
                          copy.proxy.user, copy.proxy.password,
                          targetHost, targetPort, clampedTimeoutMs(copy), cancel);
}

} // namespace quesail
