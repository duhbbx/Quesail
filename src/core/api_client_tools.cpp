// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "api_client_tools.hpp"
#include "quesail/i18n.hpp"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRandomGenerator>
#include <QSslError>
#include <QSslSocket>
#include <QStandardPaths>
#include <QUrl>

namespace quesail {

QByteArray buildGraphQlRequestBody(const QString &query, const QString &variablesJson, const QString &operationName) {
    QJsonObject obj;
    obj.insert(QStringLiteral("query"), query);
    if (!variablesJson.trimmed().isEmpty()) {
        const QJsonDocument vDoc = QJsonDocument::fromJson(variablesJson.toUtf8());
        if (vDoc.isObject()) obj.insert(QStringLiteral("variables"), vDoc.object());
    }
    if (!operationName.trimmed().isEmpty())
        obj.insert(QStringLiteral("operationName"), operationName.trimmed());
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

ApiHttpResponse executeApiHttpRequest(const ApiHttpRequest &req) {
    ApiHttpResponse out;
    const QUrl url(req.url.trimmed());
    if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        out.error = QStringLiteral("请输入有效的 HTTP / HTTPS URL");
        return out;
    }

    QNetworkAccessManager nam;
    QNetworkRequest nreq(url);
    nreq.setTransferTimeout(qMax(1000, req.timeoutMs));
    for (auto it = req.headers.cbegin(); it != req.headers.cend(); ++it) {
        nreq.setRawHeader(it.key().toUtf8(), it.value().toUtf8());
    }

    QElapsedTimer timer;
    timer.start();
    const QByteArray method = req.method.trimmed().toUpper().toUtf8();
    QNetworkReply *reply = nullptr;
    if (method == "GET") reply = nam.get(nreq);
    else if (method == "POST") reply = nam.post(nreq, req.body);
    else if (method == "PUT") reply = nam.put(nreq, req.body);
    else if (method == "DELETE") reply = nam.deleteResource(nreq);
    else if (method == "HEAD") reply = nam.head(nreq);
    else reply = nam.sendCustomRequest(nreq, method, req.body);

    if (req.ignoreSslErrors) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }

    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    out.elapsedMs = timer.elapsed();
    out.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    for (const auto &hp : reply->rawHeaderPairs())
        out.headers.insert(QString::fromUtf8(hp.first), QString::fromUtf8(hp.second));
    QByteArray body = reply->readAll();
    if (body.size() > req.maxResponseBytes) {
        body.truncate(req.maxResponseBytes);
        out.truncated = true;
    }
    out.body = std::move(body);
    if (reply->error() != QNetworkReply::NoError && out.statusCode == 0)
        out.error = reply->errorString();
    reply->deleteLater();
    return out;
}

QString prettyPrintJsonIfValid(const QByteArray &data) {
    const QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isNull())
        return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
    return QString::fromUtf8(data);
}

QByteArray computeWebSocketAcceptKey(const QByteArray &clientKeyBase64) {
    static const QByteArray kGuid = QByteArrayLiteral("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return QCryptographicHash::hash(clientKeyBase64 + kGuid, QCryptographicHash::Sha1).toBase64();
}

QByteArray encodeWebSocketClientFrame(const QByteArray &payload, quint8 opcode, const QByteArray &maskKey) {
    QByteArray mask = maskKey;
    if (mask.size() != 4) {
        mask.resize(4);
        for (int i = 0; i < 4; ++i)
            mask[i] = char(QRandomGenerator::global()->bounded(256));
    }
    QByteArray frame;
    frame.append(char(0x80 | (opcode & 0x0F)));
    const int len = payload.size();
    if (len < 126) {
        frame.append(char(0x80 | len));
    } else if (len < 65536) {
        frame.append(char(0x80 | 126));
        frame.append(char((len >> 8) & 0xFF));
        frame.append(char(len & 0xFF));
    } else {
        frame.append(char(0x80 | 127));
        const quint64 ulen = quint64(len);
        for (int shift = 56; shift >= 0; shift -= 8)
            frame.append(char((ulen >> shift) & 0xFF));
    }
    frame.append(mask);
    for (int i = 0; i < len; ++i)
        frame.append(char(payload.at(i) ^ mask.at(i % 4)));
    return frame;
}

bool decodeWebSocketServerFrame(const QByteArray &buffer, quint8 *opcodeOut, QByteArray *payloadOut, int *consumedOut) {
    if (buffer.size() < 2) return false;
    const auto *b = reinterpret_cast<const uchar *>(buffer.constData());
    const quint8 op = b[0] & 0x0F;
    const bool masked = (b[1] & 0x80) != 0;
    quint64 len = b[1] & 0x7F;
    int pos = 2;
    if (len == 126) {
        if (buffer.size() < 4) return false;
        len = (quint64(b[2]) << 8) | b[3];
        pos = 4;
    } else if (len == 127) {
        if (buffer.size() < 10) return false;
        len = 0;
        for (int i = 0; i < 8; ++i) len = (len << 8) | b[2 + i];
        pos = 10;
    }
    QByteArray mask;
    if (masked) {
        if (buffer.size() < pos + 4) return false;
        mask = buffer.mid(pos, 4);
        pos += 4;
    }
    if (quint64(buffer.size()) < quint64(pos) + len) return false;
    QByteArray payload = buffer.mid(pos, int(len));
    if (masked) {
        for (int i = 0; i < payload.size(); ++i)
            payload[i] = char(payload.at(i) ^ mask.at(i % 4));
    }
    if (opcodeOut) *opcodeOut = op;
    if (payloadOut) *payloadOut = std::move(payload);
    if (consumedOut) *consumedOut = pos + int(len);
    return true;
}

bool probeWebSocketEndpoint(const QString &urlStr, QString *statusOut, QString *errorOut, int timeoutMs) {
    const QUrl url(urlStr.trimmed());
    const bool tls = url.scheme().compare(QStringLiteral("wss"), Qt::CaseInsensitive) == 0;
    if (!tls && url.scheme().compare(QStringLiteral("ws"), Qt::CaseInsensitive) != 0) {
        if (errorOut) *errorOut = QStringLiteral("WebSocket URL 必须以 ws:// 或 wss:// 开头");
        return false;
    }
    const int port = url.port(tls ? 443 : 80);
    QSslSocket sock;
    if (tls) {
        sock.connectToHostEncrypted(url.host(), quint16(port));
        if (!sock.waitForEncrypted(timeoutMs)) {
            if (errorOut) *errorOut = sock.errorString();
            return false;
        }
    } else {
        sock.connectToHost(url.host(), quint16(port));
        if (!sock.waitForConnected(timeoutMs)) {
            if (errorOut) *errorOut = sock.errorString();
            return false;
        }
    }
    const QByteArray key = QByteArrayLiteral("dGhlIHNhbXBsZSBub25jZQ==");
    const QString path = url.path().isEmpty() ? QStringLiteral("/") : url.path();
    const QString target = url.hasQuery() ? (path + QLatin1Char('?') + url.query()) : path;
    const QByteArray req =
        "GET " + target.toUtf8() + " HTTP/1.1\r\n"
        "Host: " + url.host().toUtf8() + ":" + QByteArray::number(port) + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: " + key + "\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    sock.write(req);
    sock.waitForBytesWritten(timeoutMs);
    QByteArray resp;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs && !resp.contains("\r\n\r\n")) {
        if (!sock.waitForReadyRead(qMax(100, timeoutMs - int(timer.elapsed())))) break;
        resp += sock.readAll();
    }
    sock.close();
    const QByteArray expectedAccept = computeWebSocketAcceptKey(key);
    const bool ok = resp.contains("101") && resp.contains(expectedAccept);
    if (ok && statusOut) *statusOut = QStringLiteral("WebSocket 101 Switching Protocols");
    if (!ok && errorOut) *errorOut = quesail::trText(QStringLiteral("WebSocket 握手失败：%1")).arg(QString::fromUtf8(resp.left(200)).trimmed());
    return ok;
}

QStringList listGrpcServices(const QString &target, bool plaintext, const QString &protoPath, QString *errorOut) {
    const QString bin = QStandardPaths::findExecutable(QStringLiteral("grpcurl"));
    if (bin.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("未检测到 grpcurl，请先安装 grpcurl 以启用 gRPC 反射与调用");
        return {};
    }
    QStringList args;
    if (plaintext) args << QStringLiteral("-plaintext");
    if (!protoPath.trimmed().isEmpty()) args << QStringLiteral("-proto") << protoPath.trimmed();
    args << target.trimmed() << QStringLiteral("list");
    QProcess proc;
    proc.start(bin, args);
    if (!proc.waitForFinished(10000)) {
        proc.kill();
        if (errorOut) *errorOut = QStringLiteral("grpcurl list 超时");
        return {};
    }
    if (proc.exitCode() != 0) {
        if (errorOut) *errorOut = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        return {};
    }
    return QString::fromUtf8(proc.readAllStandardOutput()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

GrpcCallResult invokeGrpcUnary(const QString &target,
                               const QString &fullMethod,
                               const QString &jsonPayload,
                               const QMap<QString, QString> &metadata,
                               bool plaintext,
                               const QString &protoPath,
                               int timeoutMs) {
    GrpcCallResult res;
    const QString bin = QStandardPaths::findExecutable(QStringLiteral("grpcurl"));
    if (bin.isEmpty()) {
        res.error = QStringLiteral("未检测到 grpcurl，请先安装 grpcurl");
        return res;
    }
    QStringList args;
    if (plaintext) args << QStringLiteral("-plaintext");
    if (!protoPath.trimmed().isEmpty()) args << QStringLiteral("-proto") << protoPath.trimmed();
    for (auto it = metadata.cbegin(); it != metadata.cend(); ++it)
        args << QStringLiteral("-H") << QStringLiteral("%1: %2").arg(it.key(), it.value());
    args << QStringLiteral("-d") << (jsonPayload.trimmed().isEmpty() ? QStringLiteral("{}") : jsonPayload);
    args << target.trimmed() << fullMethod.trimmed();
    QProcess proc;
    proc.start(bin, args);
    if (!proc.waitForFinished(qMax(1000, timeoutMs))) {
        proc.kill();
        res.error = QStringLiteral("gRPC 调用超时");
        return res;
    }
    res.output = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    res.error = QString::fromUtf8(proc.readAllStandardError()).trimmed();
    res.ok = (proc.exitCode() == 0);
    return res;
}

} // namespace quesail
