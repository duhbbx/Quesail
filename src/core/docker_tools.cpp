// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "docker_tools.hpp"
#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <algorithm>

namespace quesail {
namespace {

QByteArray decodeChunkedBody(const QByteArray &chunked) {
    QByteArray out;
    int pos = 0;
    while (pos < chunked.size()) {
        const int lineEnd = chunked.indexOf("\r\n", pos);
        if (lineEnd < 0) break;
        const QByteArray sizeHex = chunked.mid(pos, lineEnd - pos).split(';').first().trimmed();
        bool ok = false;
        const int sz = sizeHex.toInt(&ok, 16);
        if (!ok || sz <= 0) break;
        pos = lineEnd + 2;
        if (pos + sz > chunked.size()) {
            out += chunked.mid(pos);
            break;
        }
        out += chunked.mid(pos, sz);
        pos += sz + 2;
    }
    return out;
}

QString parseHttpResponseBytes(const QByteArray &raw, int *statusOut) {
    const int hdrEnd = raw.indexOf("\r\n\r\n");
    if (hdrEnd < 0) return {};
    const QByteArray hdr = raw.left(hdrEnd);
    QByteArray body = raw.mid(hdrEnd + 4);
    const QList<QByteArray> lines = hdr.split('\n');
    if (!lines.isEmpty() && statusOut) {
        const auto parts = lines.at(0).trimmed().split(' ');
        if (parts.size() >= 2) *statusOut = parts.at(1).toInt();
    }
    const bool isChunked = hdr.toLower().contains("transfer-encoding: chunked");
    if (isChunked) body = decodeChunkedBody(body);
    return QString::fromUtf8(body);
}

QByteArray rawDockerHttpBytes(const DockerEndpoint &endpoint,
                              const QByteArray &method,
                              const QByteArray &path,
                              const QByteArray &body,
                              int *statusOut,
                              QString *errorOut,
                              int timeoutMs) {
    if (statusOut) *statusOut = 0;
    if (endpoint.useUnixSocket) {
        QLocalSocket sock;
        sock.connectToServer(endpoint.socketPath);
        if (!sock.waitForConnected(timeoutMs)) {
            if (errorOut) *errorOut = sock.errorString();
            return {};
        }
        QByteArray req = method + " " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n";
        if (!body.isEmpty()) {
            req += "Content-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n";
        }
        req += "\r\n" + body;
        sock.write(req);
        if (!sock.waitForBytesWritten(timeoutMs)) {
            if (errorOut) *errorOut = sock.errorString();
            return {};
        }
        QByteArray raw;
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs && raw.size() < 8 * 1024 * 1024) {
            if (!sock.waitForReadyRead(qMax(100, timeoutMs - int(timer.elapsed())))) break;
            raw += sock.readAll();
        }
        const int hdrEnd = raw.indexOf("\r\n\r\n");
        if (hdrEnd < 0) {
            if (errorOut) *errorOut = QStringLiteral("无效的 Docker Socket HTTP 响应");
            return {};
        }
        const QByteArray hdr = raw.left(hdrEnd);
        QByteArray payload = raw.mid(hdrEnd + 4);
        const QList<QByteArray> lines = hdr.split('\n');
        if (!lines.isEmpty() && statusOut) {
            const auto parts = lines.at(0).trimmed().split(' ');
            if (parts.size() >= 2) *statusOut = parts.at(1).toInt();
        }
        if (hdr.toLower().contains("transfer-encoding: chunked"))
            payload = decodeChunkedBody(payload);
        return payload;
    }

    QNetworkAccessManager nam;
    QUrl url;
    url.setScheme(endpoint.useTls ? QStringLiteral("https") : QStringLiteral("http"));
    url.setHost(endpoint.host);
    url.setPort(endpoint.port > 0 ? endpoint.port : 2375);
    const QString fullPath = QString::fromUtf8(path);
    const int qPos = fullPath.indexOf(QLatin1Char('?'));
    if (qPos >= 0) {
        url.setPath(fullPath.left(qPos));
        url.setQuery(fullPath.mid(qPos + 1));
    } else {
        url.setPath(fullPath);
    }
    QNetworkRequest req(url);
    req.setTransferTimeout(timeoutMs);
    if (!body.isEmpty()) req.setRawHeader("Content-Type", "application/json");
    QNetworkReply *reply = nullptr;
    if (method == "POST") reply = nam.post(req, body);
    else if (method == "DELETE") reply = nam.deleteResource(req);
    else reply = nam.get(req);
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    if (statusOut) *statusOut = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray payload = reply->readAll();
    if (reply->error() != QNetworkReply::NoError && (!statusOut || *statusOut == 0) && errorOut)
        *errorOut = reply->errorString();
    reply->deleteLater();
    return payload;
}

} // namespace

DockerEndpoint parseDockerEndpoint(const QString &hostOrSocket, int port, bool useTls) {
    DockerEndpoint ep;
    const QString t = hostOrSocket.trimmed();
    if (t.isEmpty() || t.startsWith(QLatin1Char('/')) || t.startsWith(QStringLiteral("unix://"), Qt::CaseInsensitive)) {
        ep.useUnixSocket = true;
        if (t.isEmpty()) ep.socketPath = QStringLiteral("/var/run/docker.sock");
        else if (t.startsWith(QStringLiteral("unix://"), Qt::CaseInsensitive)) ep.socketPath = t.mid(7);
        else ep.socketPath = t;
        return ep;
    }
    ep.useUnixSocket = false;
    ep.useTls = useTls;
    QString host = t;
    if (host.startsWith(QStringLiteral("tcp://"), Qt::CaseInsensitive)) host = host.mid(6);
    if (host.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) { ep.useTls = true; host = host.mid(8); }
    if (host.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) { ep.useTls = false; host = host.mid(7); }
    ep.host = host.section(QLatin1Char(':'), 0, 0);
    ep.port = port > 0 ? port : 2375;
    return ep;
}

QVector<DockerLogLine> demuxDockerLogFrames(const QByteArray &raw, int maxLines) {
    QVector<DockerLogLine> out;
    const int cap = qMax(1, maxLines);
    int pos = 0;
    const uchar *bytes = reinterpret_cast<const uchar *>(raw.constData());
    const int n = raw.size();
    bool looksMuxed = (n >= 8 && (bytes[0] == 1 || bytes[0] == 2) && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0);
    if (looksMuxed) {
        while (pos + 8 <= n && int(out.size()) < cap) {
            const int st = bytes[pos];
            const quint32 len = (quint32(bytes[pos + 4]) << 24) |
                                (quint32(bytes[pos + 5]) << 16) |
                                (quint32(bytes[pos + 6]) << 8) |
                                quint32(bytes[pos + 7]);
            pos += 8;
            if (len == 0 || pos + int(len) > n) break;
            const QString chunk = QString::fromUtf8(raw.constData() + pos, int(len));
            pos += int(len);
            for (const QString &line : chunk.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                if (int(out.size()) >= cap) break;
                out.append(DockerLogLine{st, line});
            }
        }
        return out;
    }
    for (const QString &line : QString::fromUtf8(raw).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        if (int(out.size()) >= cap) break;
        out.append(DockerLogLine{1, line});
    }
    return out;
}

QString dockerRawHttpRequest(const DockerEndpoint &endpoint,
                             const QByteArray &method,
                             const QByteArray &path,
                             const QByteArray &body,
                             int *statusOut,
                             QString *errorOut,
                             int timeoutMs) {
    const QByteArray b = rawDockerHttpBytes(endpoint, method, path, body, statusOut, errorOut, timeoutMs);
    Q_UNUSED(parseHttpResponseBytes);
    return QString::fromUtf8(b);
}

bool pingDockerEngine(const DockerEndpoint &endpoint, QString *versionOut, QString *errorOut) {
    int status = 0;
    const QString ping = dockerRawHttpRequest(endpoint, "GET", "/_ping", {}, &status, errorOut);
    if (status != 200 || !ping.trimmed().startsWith(QStringLiteral("OK"))) {
        if (errorOut && errorOut->isEmpty())
            *errorOut = quesail::trText(QStringLiteral("Docker 引擎未响应 OK (HTTP %1)")).arg(status);
        return false;
    }
    if (versionOut) {
        int vStatus = 0;
        const QString vBody = dockerRawHttpRequest(endpoint, "GET", "/version", {}, &vStatus, nullptr);
        if (vStatus == 200) {
            const auto o = QJsonDocument::fromJson(vBody.toUtf8()).object();
            *versionOut = QStringLiteral("Docker %1 (API %2)").arg(
                o.value(QStringLiteral("Version")).toString(),
                o.value(QStringLiteral("ApiVersion")).toString());
        } else {
            *versionOut = QStringLiteral("Docker Engine");
        }
    }
    return true;
}

QVector<DockerApiContainerInfo> listDockerContainers(const DockerEndpoint &endpoint, bool all, QString *errorOut) {
    QVector<DockerApiContainerInfo> out;
    int status = 0;
    const QString body = dockerRawHttpRequest(endpoint, "GET", all ? "/containers/json?all=1" : "/containers/json", {}, &status, errorOut);
    if (status != 200) return out;
    const QJsonArray arr = QJsonDocument::fromJson(body.toUtf8()).array();
    for (const auto &v : arr) {
        const QJsonObject o = v.toObject();
        DockerApiContainerInfo info;
        info.id = o.value(QStringLiteral("Id")).toString();
        info.shortId = info.id.left(12);
        const auto names = o.value(QStringLiteral("Names")).toArray();
        info.name = names.isEmpty() ? info.shortId : names.at(0).toString();
        if (info.name.startsWith(QLatin1Char('/'))) info.name.remove(0, 1);
        info.image = o.value(QStringLiteral("Image")).toString();
        info.state = o.value(QStringLiteral("State")).toString();
        info.status = o.value(QStringLiteral("Status")).toString();
        info.composeProject = o.value(QStringLiteral("Labels")).toObject()
                                  .value(QStringLiteral("com.docker.compose.project")).toString();
        out.append(std::move(info));
    }
    return out;
}

QVector<DockerImageInfo> listDockerImages(const DockerEndpoint &endpoint, QString *errorOut) {
    QVector<DockerImageInfo> out;
    int status = 0;
    const QString body = dockerRawHttpRequest(endpoint, "GET", "/images/json", {}, &status, errorOut);
    if (status != 200) return out;
    for (const auto &v : QJsonDocument::fromJson(body.toUtf8()).array()) {
        const QJsonObject o = v.toObject();
        DockerImageInfo info;
        info.id = o.value(QStringLiteral("Id")).toString().section(QLatin1Char(':'), -1).left(12);
        for (const auto &t : o.value(QStringLiteral("RepoTags")).toArray())
            info.tags << t.toString();
        info.sizeBytes = o.value(QStringLiteral("Size")).toVariant().toLongLong();
        out.append(std::move(info));
    }
    return out;
}

bool dockerContainerAction(const DockerEndpoint &endpoint, const QString &containerId, const QString &action, QString *errorOut) {
    int status = 0;
    const QByteArray method = (action == QLatin1String("delete") || action == QLatin1String("rm")) ? QByteArrayLiteral("DELETE") : QByteArrayLiteral("POST");
    const QByteArray path = (method == "DELETE")
        ? ("/containers/" + QUrl::toPercentEncoding(containerId) + "?force=1")
        : ("/containers/" + QUrl::toPercentEncoding(containerId) + "/" + action.toUtf8());
    dockerRawHttpRequest(endpoint, method, path, {}, &status, errorOut);
    return status >= 200 && status < 300;
}

QVector<DockerLogLine> fetchDockerContainerLogs(const DockerEndpoint &endpoint, const QString &containerId, int tail, QString *errorOut) {
    int status = 0;
    const QByteArray path = "/containers/" + QUrl::toPercentEncoding(containerId) +
                            "/logs?stdout=1&stderr=1&tail=" + QByteArray::number(qBound(1, tail, 2000));
    const QByteArray raw = rawDockerHttpBytes(endpoint, "GET", path, {}, &status, errorOut, 8000);
    if (status != 200) return {};
    return demuxDockerLogFrames(raw, qBound(1, tail, 2000));
}

} // namespace quesail
