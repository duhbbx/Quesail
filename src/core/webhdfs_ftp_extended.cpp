// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/webhdfs_ftp_extended.hpp"

#include "object_storage_extended.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSslError>
#include <QSslSocket>
#include <QTimer>
#include <QUrl>

namespace quesail {
namespace {

constexpr int kMaxRedirectHops = 5;
constexpr qint64 kMaxJsonResponseBytes = 8 * 1024 * 1024;
constexpr qint64 kSmallUploadBufferBytes = 8 * 1024 * 1024;
constexpr qint64 kTransferChunkBytes = 64 * 1024;

QString normalizeHdfsPath(QString path) {
    path = path.trimmed();
    if (path.isEmpty())
        return QStringLiteral("/");
    if (!path.startsWith(QLatin1Char('/')))
        path.prepend(QLatin1Char('/'));
    while (path.size() > 1 && path.endsWith(QLatin1Char('/')))
        path.chop(1);
    return path;
}

QString parseWebHdfsErrorMessage(const QByteArray &body, int statusCode, const QString &fallback) {
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        const QJsonObject ex = doc.object().value(QStringLiteral("RemoteException")).toObject();
        const QString msg = ex.value(QStringLiteral("message")).toString().trimmed();
        const QString name = ex.value(QStringLiteral("exception")).toString().trimmed();
        if (!msg.isEmpty())
            return name.isEmpty() ? msg : QStringLiteral("%1: %2").arg(name, msg);
    }
    if (!fallback.trimmed().isEmpty())
        return statusCode > 0 ? QStringLiteral("HTTP %1: %2").arg(statusCode).arg(fallback.trimmed()) : fallback.trimmed();
    return statusCode > 0 ? quesail::trText(QStringLiteral("WebHDFS 请求失败（HTTP %1）")).arg(statusCode)
                          : quesail::trText(QStringLiteral("WebHDFS 请求失败"));
}

bool isRedirectStatus(int code) {
    return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

bool parseWebHdfsBoolean(const QByteArray &body, bool *valueOut) {
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject())
        return false;
    const QJsonValue v = doc.object().value(QStringLiteral("boolean"));
    if (!v.isBool())
        return false;
    if (valueOut)
        *valueOut = v.toBool();
    return true;
}

struct HttpSyncResponse {
    int statusCode = 0;
    QByteArray body;
    QUrl location;
    QNetworkReply::NetworkError netError = QNetworkReply::NoError;
    QString errorString;
    bool timedOut = false;
    bool tooLarge = false;
};

QNetworkRequest makeManualRedirectRequest(const QUrl &url) {
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setRawHeader("Accept", "application/json, application/octet-stream;q=0.9, */*;q=0.8");
    return req;
}

HttpSyncResponse executeHttpRequest(QNetworkAccessManager &nam,
                                    const QByteArray &method,
                                    const QUrl &url,
                                    const QByteArray &payload,
                                    QIODevice *payloadDevice,
                                    qint64 explicitContentLength,
                                    bool ignoreSslErrors,
                                    int timeoutMs,
                                    QIODevice *downloadSink = nullptr,
                                    qint64 maxDownloadBytes = kMaxJsonResponseBytes) {
    HttpSyncResponse resp;
    QNetworkRequest req = makeManualRedirectRequest(url);
    if (explicitContentLength >= 0) {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
        req.setHeader(QNetworkRequest::ContentLengthHeader, explicitContentLength);
    }

    QNetworkReply *reply = nullptr;
    if (method == "GET") {
        reply = nam.get(req);
    } else if (method == "PUT") {
        if (payloadDevice)
            reply = nam.put(req, payloadDevice);
        else
            reply = nam.put(req, payload);
    } else if (method == "DELETE") {
        reply = nam.deleteResource(req);
    } else {
        if (payloadDevice)
            reply = nam.sendCustomRequest(req, method, payloadDevice);
        else
            reply = nam.sendCustomRequest(req, method, payload);
    }

    if (ignoreSslErrors) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    qint64 streamedBytes = 0;

    QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
        resp.timedOut = true;
        reply->abort();
    });

    if (downloadSink) {
        QObject::connect(reply, &QIODevice::readyRead, &loop, [&] {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            // Do not stream redirect or error bodies into the destination file.
            if (isRedirectStatus(status) || (status >= 400)) {
                if (int(resp.body.size()) < int(kMaxJsonResponseBytes))
                    resp.body.append(reply->read(kMaxJsonResponseBytes - resp.body.size()));
                return;
            }
            while (reply->bytesAvailable() > 0) {
                const QByteArray chunk = reply->read(kTransferChunkBytes);
                if (chunk.isEmpty())
                    break;
                streamedBytes += chunk.size();
                if (maxDownloadBytes > 0 && streamedBytes > maxDownloadBytes) {
                    resp.tooLarge = true;
                    reply->abort();
                    return;
                }
                if (downloadSink->write(chunk) != chunk.size()) {
                    resp.errorString = quesail::trText(QStringLiteral("写入本地文件失败"));
                    reply->abort();
                    return;
                }
            }
        });
    }

    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(timeoutMs > 0 ? timeoutMs : 15000);
    loop.exec();
    timer.stop();

    resp.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    resp.netError = reply->error();
    if (resp.errorString.isEmpty() && resp.netError != QNetworkReply::NoError)
        resp.errorString = reply->errorString();
    const QVariant locAttr = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
    if (locAttr.isValid()) {
        const QUrl target = locAttr.toUrl();
        resp.location = target.isRelative() ? url.resolved(target) : target;
    } else if (reply->hasRawHeader("Location")) {
        const QUrl target = QUrl::fromEncoded(reply->rawHeader("Location").trimmed());
        resp.location = target.isRelative() ? url.resolved(target) : target;
    }

    if (downloadSink) {
        if (!isRedirectStatus(resp.statusCode) && resp.statusCode < 400 && !resp.tooLarge && resp.errorString.isEmpty()) {
            const QByteArray tail = reply->readAll();
            if (!tail.isEmpty()) {
                streamedBytes += tail.size();
                if (maxDownloadBytes > 0 && streamedBytes > maxDownloadBytes)
                    resp.tooLarge = true;
                else if (downloadSink->write(tail) != tail.size())
                    resp.errorString = quesail::trText(QStringLiteral("写入本地文件失败"));
            }
        } else {
            const QByteArray tail = reply->read(kMaxJsonResponseBytes);
            if (int(resp.body.size()) < int(kMaxJsonResponseBytes))
                resp.body.append(tail.left(int(kMaxJsonResponseBytes) - int(resp.body.size())));
        }
        if (resp.statusCode >= 200 && resp.statusCode < 300)
            resp.body.clear();
        resp.netError = (resp.tooLarge || resp.timedOut) ? reply->error() : resp.netError;
        if (resp.tooLarge)
            resp.errorString = quesail::trText(QStringLiteral("文件大小超出下载上限"));
        else if (resp.timedOut)
            resp.errorString = quesail::trText(QStringLiteral("WebHDFS 下载超时"));
        // Store actual streamed byte count only via caller tracking if needed.
        Q_UNUSED(streamedBytes);
    } else {
        resp.body = reply->read(kMaxJsonResponseBytes + 1);
        if (resp.body.size() > kMaxJsonResponseBytes) {
            resp.tooLarge = true;
            resp.body.truncate(int(kMaxJsonResponseBytes));
            resp.errorString = quesail::trText(QStringLiteral("WebHDFS 响应超出大小限制"));
        } else if (resp.timedOut) {
            resp.errorString = quesail::trText(QStringLiteral("WebHDFS 请求超时"));
        }
    }

    reply->deleteLater();
    return resp;
}

WebHdfsFileStatus parseSingleStatusObject(const QJsonObject &obj, const QString &baseDir) {
    WebHdfsFileStatus st;
    st.pathSuffix = obj.value(QStringLiteral("pathSuffix")).toString();
    st.isDirectory = obj.value(QStringLiteral("type")).toString().compare(QStringLiteral("DIRECTORY"), Qt::CaseInsensitive) == 0;
    st.length = quesail::jsonInteger(obj.value(QStringLiteral("length")), 0);
    st.permission = obj.value(QStringLiteral("permission")).toString();
    st.owner = obj.value(QStringLiteral("owner")).toString();
    st.group = obj.value(QStringLiteral("group")).toString();
    st.replication = int(quesail::jsonInteger(obj.value(QStringLiteral("replication")), 0));
    st.blockSize = quesail::jsonInteger(obj.value(QStringLiteral("blockSize")), 0);
    st.modificationTimeMs = quesail::jsonInteger(obj.value(QStringLiteral("modificationTime")), 0);
    if (st.pathSuffix.isEmpty())
        st.fullPath = baseDir.size() > 1 && baseDir.endsWith(QLatin1Char('/')) ? baseDir.left(int(baseDir.size()) - 1) : baseDir;
    else
        st.fullPath = baseDir + st.pathSuffix;
    return st;
}

// ---- FTP / FTPS helpers ----
QString sanitizeFtpArg(const QString &raw) {
    QString out;
    out.reserve(int(raw.size()));
    for (const QChar ch : raw) {
        if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n') || ch == QLatin1Char('\0'))
            continue;
        out.append(ch);
    }
    return out;
}

QString redactFtpSecret(QString text, const QString &secret) {
    if (!secret.isEmpty() && text.contains(secret))
        text.replace(secret, QStringLiteral("***"));
    return text;
}

QString stripFtpScheme(QString endpoint, bool *useTlsOut) {
    endpoint = endpoint.trimmed();
    if (endpoint.startsWith(QStringLiteral("ftps://"), Qt::CaseInsensitive)) {
        if (useTlsOut)
            *useTlsOut = true;
        endpoint = endpoint.mid(7);
    } else if (endpoint.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
        if (useTlsOut)
            *useTlsOut = true;
        endpoint = endpoint.mid(8);
    } else if (endpoint.startsWith(QStringLiteral("ftp://"), Qt::CaseInsensitive)) {
        if (useTlsOut)
            *useTlsOut = false;
        endpoint = endpoint.mid(6);
    } else if (endpoint.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) {
        if (useTlsOut)
            *useTlsOut = false;
        endpoint = endpoint.mid(7);
    }
    while (endpoint.endsWith(QLatin1Char('/')))
        endpoint.chop(1);
    return endpoint;
}

void splitFtpHostPort(const QString &authority, int defaultPort, QString *hostOut, int *portOut) {
    const QString cleaned = authority.section(QLatin1Char('/'), 0, 0).trimmed();
    if (cleaned.startsWith(QLatin1Char('['))) {
        const int close = cleaned.indexOf(QLatin1Char(']'));
        if (close > 0) {
            *hostOut = cleaned.mid(1, close - 1);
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
            *hostOut = cleaned.left(colon);
            *portOut = parsed;
            return;
        }
    }
    *hostOut = cleaned;
    *portOut = defaultPort;
}

bool readFtpReply(QTcpSocket &sock, int timeoutMs, int *codeOut, QString *textOut) {
    QElapsedTimer timer;
    timer.start();
    QString fullText;
    int firstCode = 0;
    int totalBytes = 0;
    while (timer.elapsed() < timeoutMs) {
        if (!sock.canReadLine()) {
            const int rem = qMax(50, timeoutMs - int(timer.elapsed()));
            if (!sock.waitForReadyRead(rem))
                return false;
            continue;
        }
        QByteArray line = sock.readLine(8192);
        totalBytes += int(line.size());
        if (totalBytes > 64 * 1024)
            return false;
        if (line.endsWith('\n'))
            line.chop(1);
        if (line.endsWith('\r'))
            line.chop(1);
        fullText += QString::fromUtf8(line) + QLatin1Char('\n');
        if (int(line.size()) >= 4 &&
            line.at(0) >= '0' && line.at(0) <= '9' &&
            line.at(1) >= '0' && line.at(1) <= '9' &&
            line.at(2) >= '0' && line.at(2) <= '9') {
            const int code = line.left(3).toInt();
            if (firstCode == 0)
                firstCode = code;
            if (line.at(3) == ' ' && code == firstCode) {
                if (codeOut)
                    *codeOut = code;
                if (textOut)
                    *textOut = fullText.trimmed();
                return true;
            }
        }
    }
    return false;
}

bool sendFtpCmd(QTcpSocket &sock, const QByteArray &cmd, int timeoutMs, int *codeOut, QString *textOut) {
    sock.write(cmd + "\r\n");
    if (!sock.waitForBytesWritten(timeoutMs))
        return false;
    return readFtpReply(sock, timeoutMs, codeOut, textOut);
}

bool parsePasvReply(const QString &response, const QString &fallbackHost, QString *hostOut, int *portOut) {
    static const QRegularExpression re(
        QStringLiteral("\\((\\d+),(\\d+),(\\d+),(\\d+),(\\d+),(\\d+)\\)"));
    const auto m = re.match(response);
    if (!m.hasMatch())
        return false;
    const int p1 = m.captured(5).toInt();
    const int p2 = m.captured(6).toInt();
    const int port = p1 * 256 + p2;
    if (port < 1 || port > 65535)
        return false;
    QString host = QStringLiteral("%1.%2.%3.%4")
        .arg(m.captured(1), m.captured(2), m.captured(3), m.captured(4));
    if (host == QLatin1String("0.0.0.0"))
        host = fallbackHost;
    *hostOut = host;
    *portOut = port;
    return true;
}

bool connectAndLoginFtpEx(const ObjectStorageProfile &profile,
                          const FtpTransferOptions &opts,
                          QSslSocket &ctrl,
                          QString *hostOut,
                          bool *useTlsOut,
                          QString *errorOut) {
    bool useTls = opts.explicitTls || profile.useTls;
    const QString authority = stripFtpScheme(profile.endpoint, &useTls);
    if (opts.explicitTls)
        useTls = true;
    QString host;
    int port = 21;
    splitFtpHostPort(authority, 21, &host, &port);
    if (host.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请输入有效的 FTP 主机地址"));
        return false;
    }
    const int timeoutMs = opts.timeoutMs > 0 ? opts.timeoutMs : 15000;
    const bool ignoreSsl = opts.ignoreSslErrors || profile.ignoreSslErrors;
    if (ignoreSsl) {
        QObject::connect(&ctrl, QOverload<const QList<QSslError> &>::of(&QSslSocket::sslErrors),
                         &ctrl, [&ctrl](const QList<QSslError> &) {
            ctrl.ignoreSslErrors();
        });
    }
    ctrl.connectToHost(host, quint16(port));
    if (!ctrl.waitForConnected(timeoutMs)) {
        if (errorOut)
            *errorOut = redactFtpSecret(ctrl.errorString(), profile.secretAccessKey);
        return false;
    }

    int code = 0;
    QString text;
    if (!readFtpReply(ctrl, timeoutMs, &code, &text) || code / 100 != 2) {
        if (errorOut)
            *errorOut = text.isEmpty() ? quesail::trText(QStringLiteral("未收到有效的 FTP 欢迎响应")) : text;
        return false;
    }

    if (useTls) {
        if (!sendFtpCmd(ctrl, "AUTH TLS", timeoutMs, &code, &text) || code != 234) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("FTP 服务器拒绝 AUTH TLS：%1")).arg(text);
            return false;
        }
        ctrl.startClientEncryption();
        if (!ctrl.waitForEncrypted(timeoutMs)) {
            if (errorOut)
                *errorOut = redactFtpSecret(ctrl.errorString(), profile.secretAccessKey);
            return false;
        }
        if (!sendFtpCmd(ctrl, "PBSZ 0", timeoutMs, &code, &text) || code / 100 != 2) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("FTPS PBSZ 0 失败：%1")).arg(text);
            return false;
        }
        if (!sendFtpCmd(ctrl, "PROT P", timeoutMs, &code, &text) || code / 100 != 2) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("FTPS PROT P 失败：%1")).arg(text);
            return false;
        }
    }

    const QString user = profile.accessKeyId.trimmed().isEmpty()
        ? QStringLiteral("anonymous")
        : sanitizeFtpArg(profile.accessKeyId.trimmed());
    if (!sendFtpCmd(ctrl, "USER " + user.toUtf8(), timeoutMs, &code, &text)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("FTP USER 命令超时"));
        return false;
    }
    if (code == 331) {
        const QString pass = profile.secretAccessKey.isEmpty() && user == QLatin1String("anonymous")
            ? QStringLiteral("quesail@local")
            : sanitizeFtpArg(profile.secretAccessKey);
        if (!sendFtpCmd(ctrl, "PASS " + pass.toUtf8(), timeoutMs, &code, &text) || code / 100 != 2) {
            if (errorOut)
                *errorOut = redactFtpSecret(text.isEmpty() ? quesail::trText(QStringLiteral("FTP 认证失败")) : text,
                                            profile.secretAccessKey);
            return false;
        }
    } else if (code / 100 != 2) {
        if (errorOut)
            *errorOut = redactFtpSecret(text, profile.secretAccessKey);
        return false;
    }

    if (hostOut)
        *hostOut = host;
    if (useTlsOut)
        *useTlsOut = useTls;
    return true;
}

bool openPassiveDataSocket(QSslSocket &ctrl,
                           const QString &ctrlHost,
                           bool useTls,
                           bool ignoreSslErrors,
                           int timeoutMs,
                           QSslSocket &dataSock,
                           QString *errorOut) {
    int code = 0;
    QString text;
    QString dataHost;
    int dataPort = -1;

    // Prefer RFC 2428 EPSV, falling back to classic PASV.
    if (sendFtpCmd(ctrl, "EPSV", timeoutMs, &code, &text) && code == 229) {
        const int parsed = parseEpsvPort(text);
        if (parsed > 0) {
            dataHost = ctrlHost;
            dataPort = parsed;
        }
    }
    if (dataPort < 0) {
        if (!sendFtpCmd(ctrl, "PASV", timeoutMs, &code, &text) || code != 227) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("FTP EPSV/PASV 失败：%1")).arg(text);
            return false;
        }
        if (!parsePasvReply(text, ctrlHost, &dataHost, &dataPort)) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("无法解析 FTP PASV 地址：%1")).arg(text);
            return false;
        }
    }

    if (useTls && ignoreSslErrors) {
        QObject::connect(&dataSock, QOverload<const QList<QSslError> &>::of(&QSslSocket::sslErrors),
                         &dataSock, [&dataSock](const QList<QSslError> &) {
            dataSock.ignoreSslErrors();
        });
    }
    dataSock.connectToHost(dataHost, quint16(dataPort));
    if (!dataSock.waitForConnected(timeoutMs)) {
        if (errorOut)
            *errorOut = dataSock.errorString();
        return false;
    }
    return true;
}

} // namespace

// ---- WebHDFS implementation ----

QVector<WebHdfsFileStatus> parseWebHdfsDetailedStatusJson(const QByteArray &json,
                                                          const QString &parentPath) {
    QVector<WebHdfsFileStatus> out;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject())
        return out;

    QString base = normalizeHdfsPath(parentPath);
    if (!base.endsWith(QLatin1Char('/')))
        base.append(QLatin1Char('/'));

    const QJsonObject root = doc.object();
    if (root.contains(QStringLiteral("FileStatuses"))) {
        const QJsonArray arr = root.value(QStringLiteral("FileStatuses")).toObject()
            .value(QStringLiteral("FileStatus")).toArray();
        out.reserve(int(arr.size()));
        for (const QJsonValue &v : arr) {
            if (!v.isObject())
                continue;
            out.append(parseSingleStatusObject(v.toObject(), base));
        }
    } else if (root.contains(QStringLiteral("FileStatus"))) {
        const QJsonObject obj = root.value(QStringLiteral("FileStatus")).toObject();
        if (!obj.isEmpty())
            out.append(parseSingleStatusObject(obj, base));
    }
    return out;
}

QVector<WebHdfsFileStatus> listWebHdfsDirectory(const ObjectStorageProfile &profile,
                                                const QString &path,
                                                QString *errorOut,
                                                int timeoutMs) {
    const QString normPath = normalizeHdfsPath(path);
    QUrl url = buildWebHdfsUrl(profile, normPath, QStringLiteral("LISTSTATUS"));
    QNetworkAccessManager nam;
    HttpSyncResponse resp;
    for (int hop = 0; hop <= kMaxRedirectHops; ++hop) {
        resp = executeHttpRequest(nam, "GET", url, {}, nullptr, -1, profile.ignoreSslErrors, timeoutMs);
        if (isRedirectStatus(resp.statusCode) && resp.location.isValid() && hop < kMaxRedirectHops) {
            url = resp.location;
            continue;
        }
        break;
    }
    if (resp.statusCode < 200 || resp.statusCode >= 300 || resp.tooLarge || resp.timedOut) {
        if (errorOut)
            *errorOut = parseWebHdfsErrorMessage(resp.body, resp.statusCode, resp.errorString);
        return {};
    }
    return parseWebHdfsDetailedStatusJson(resp.body, normPath);
}

RemoteFsOpResult webHdfsDownload(const ObjectStorageProfile &profile,
                                 const QString &remotePath,
                                 const QString &localPath,
                                 qint64 maxBytes,
                                 int timeoutMs) {
    RemoteFsOpResult out;
    const QString normPath = normalizeHdfsPath(remotePath);
    if (localPath.trimmed().isEmpty()) {
        out.error = quesail::trText(QStringLiteral("本地保存路径不能为空"));
        return out;
    }
    QSaveFile saveFile(localPath);
    if (!saveFile.open(QIODevice::WriteOnly)) {
        out.error = quesail::trText(QStringLiteral("无法写入本地文件：%1")).arg(saveFile.errorString());
        return out;
    }

    QUrl url = buildWebHdfsUrl(profile, normPath, QStringLiteral("OPEN"));
    QNetworkAccessManager nam;
    HttpSyncResponse resp;
    for (int hop = 0; hop <= kMaxRedirectHops; ++hop) {
        resp = executeHttpRequest(nam, "GET", url, {}, nullptr, -1,
                                  profile.ignoreSslErrors, timeoutMs, &saveFile, maxBytes);
        if (isRedirectStatus(resp.statusCode) && resp.location.isValid() && hop < kMaxRedirectHops) {
            url = resp.location;
            continue;
        }
        break;
    }
    if (resp.statusCode < 200 || resp.statusCode >= 300 || resp.tooLarge || resp.timedOut ||
        (resp.netError != QNetworkReply::NoError && resp.errorString.size() > 0)) {
        saveFile.cancelWriting();
        out.error = parseWebHdfsErrorMessage(resp.body, resp.statusCode, resp.errorString);
        return out;
    }
    const qint64 written = saveFile.pos();
    if (!saveFile.commit()) {
        out.error = quesail::trText(QStringLiteral("提交本地文件失败：%1")).arg(saveFile.errorString());
        return out;
    }
    out.ok = true;
    out.bytesTransferred = written;
    out.message = quesail::trText(QStringLiteral("已下载：%1（%2 字节）")).arg(normPath).arg(written);
    return out;
}

RemoteFsOpResult webHdfsUpload(const ObjectStorageProfile &profile,
                               const QString &localPath,
                               const QString &remotePath,
                               bool overwrite,
                               int timeoutMs) {
    RemoteFsOpResult out;
    QFile file(localPath);
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
        out.error = quesail::trText(QStringLiteral("无法读取本地文件：%1")).arg(localPath);
        return out;
    }
    const qint64 fileSize = file.size();
    const QString normPath = normalizeHdfsPath(remotePath);

    QMap<QString, QString> params;
    params.insert(QStringLiteral("overwrite"), overwrite ? QStringLiteral("true") : QStringLiteral("false"));
    const QUrl nnUrl = buildWebHdfsUrl(profile, normPath, QStringLiteral("CREATE"), params);

    QNetworkAccessManager nam;
    // Step 1: NameNode CREATE returns 307 Temporary Redirect with DataNode Location.
    const HttpSyncResponse step1 = executeHttpRequest(
        nam, "PUT", nnUrl, QByteArray(), nullptr, 0, profile.ignoreSslErrors, timeoutMs);
    if (!isRedirectStatus(step1.statusCode) || !step1.location.isValid()) {
        out.error = parseWebHdfsErrorMessage(
            step1.body, step1.statusCode,
            step1.errorString.isEmpty()
                ? quesail::trText(QStringLiteral("WebHDFS NameNode 未返回 DataNode 重定向地址"))
                : step1.errorString);
        return out;
    }

    // Step 2: PUT file payload directly to redirected DataNode URL.
    HttpSyncResponse step2;
    if (fileSize <= kSmallUploadBufferBytes) {
        const QByteArray data = file.readAll();
        step2 = executeHttpRequest(nam, "PUT", step1.location, data, nullptr,
                                   data.size(), profile.ignoreSslErrors, timeoutMs);
    } else {
        step2 = executeHttpRequest(nam, "PUT", step1.location, QByteArray(), &file,
                                   fileSize, profile.ignoreSslErrors, timeoutMs);
    }
    if (step2.statusCode < 200 || step2.statusCode >= 300 || step2.timedOut) {
        out.error = parseWebHdfsErrorMessage(step2.body, step2.statusCode, step2.errorString);
        return out;
    }
    out.ok = true;
    out.bytesTransferred = fileSize;
    out.message = quesail::trText(QStringLiteral("已上传：%1（%2 字节）")).arg(normPath).arg(fileSize);
    return out;
}

RemoteFsOpResult webHdfsMkdirs(const ObjectStorageProfile &profile,
                               const QString &remotePath,
                               int timeoutMs) {
    RemoteFsOpResult out;
    const QString normPath = normalizeHdfsPath(remotePath);
    const QUrl url = buildWebHdfsUrl(profile, normPath, QStringLiteral("MKDIRS"));
    QNetworkAccessManager nam;
    const HttpSyncResponse resp = executeHttpRequest(
        nam, "PUT", url, QByteArray(), nullptr, 0, profile.ignoreSslErrors, timeoutMs);
    if (resp.statusCode < 200 || resp.statusCode >= 300 || resp.timedOut) {
        out.error = parseWebHdfsErrorMessage(resp.body, resp.statusCode, resp.errorString);
        return out;
    }
    bool okFlag = true;
    if (parseWebHdfsBoolean(resp.body, &okFlag) && !okFlag) {
        out.error = quesail::trText(QStringLiteral("WebHDFS 创建目录失败：%1")).arg(normPath);
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已创建目录：%1")).arg(normPath);
    return out;
}

RemoteFsOpResult webHdfsRename(const ObjectStorageProfile &profile,
                               const QString &srcPath,
                               const QString &dstPath,
                               int timeoutMs) {
    RemoteFsOpResult out;
    const QString normSrc = normalizeHdfsPath(srcPath);
    const QString normDst = normalizeHdfsPath(dstPath);
    QMap<QString, QString> params;
    params.insert(QStringLiteral("destination"), normDst);
    const QUrl url = buildWebHdfsUrl(profile, normSrc, QStringLiteral("RENAME"), params);
    QNetworkAccessManager nam;
    const HttpSyncResponse resp = executeHttpRequest(
        nam, "PUT", url, QByteArray(), nullptr, 0, profile.ignoreSslErrors, timeoutMs);
    if (resp.statusCode < 200 || resp.statusCode >= 300 || resp.timedOut) {
        out.error = parseWebHdfsErrorMessage(resp.body, resp.statusCode, resp.errorString);
        return out;
    }
    bool okFlag = true;
    if (parseWebHdfsBoolean(resp.body, &okFlag) && !okFlag) {
        out.error = quesail::trText(QStringLiteral("WebHDFS 重命名失败：%1 -> %2")).arg(normSrc, normDst);
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已重命名为：%1")).arg(normDst);
    return out;
}

RemoteFsOpResult webHdfsDelete(const ObjectStorageProfile &profile,
                               const QString &remotePath,
                               bool recursive,
                               int timeoutMs) {
    RemoteFsOpResult out;
    const QString normPath = normalizeHdfsPath(remotePath);
    QMap<QString, QString> params;
    params.insert(QStringLiteral("recursive"), recursive ? QStringLiteral("true") : QStringLiteral("false"));
    const QUrl url = buildWebHdfsUrl(profile, normPath, QStringLiteral("DELETE"), params);
    QNetworkAccessManager nam;
    const HttpSyncResponse resp = executeHttpRequest(
        nam, "DELETE", url, QByteArray(), nullptr, -1, profile.ignoreSslErrors, timeoutMs);
    if (resp.statusCode < 200 || resp.statusCode >= 300 || resp.timedOut) {
        out.error = parseWebHdfsErrorMessage(resp.body, resp.statusCode, resp.errorString);
        return out;
    }
    bool okFlag = true;
    if (parseWebHdfsBoolean(resp.body, &okFlag) && !okFlag) {
        out.error = quesail::trText(QStringLiteral("WebHDFS 删除失败：%1")).arg(normPath);
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已删除：%1")).arg(normPath);
    return out;
}

RemoteFsOpResult webHdfsSetPermission(const ObjectStorageProfile &profile,
                                      const QString &remotePath,
                                      const QString &octalPerm,
                                      int timeoutMs) {
    RemoteFsOpResult out;
    const QString perm = octalPerm.trimmed();
    static const QRegularExpression permRe(QStringLiteral("^[0-7]{3,4}$"));
    if (!permRe.match(perm).hasMatch()) {
        out.error = quesail::trText(QStringLiteral("权限格式无效，请使用 3-4 位八进制数字（如 755）"));
        return out;
    }
    const QString normPath = normalizeHdfsPath(remotePath);
    QMap<QString, QString> params;
    params.insert(QStringLiteral("permission"), perm);
    const QUrl url = buildWebHdfsUrl(profile, normPath, QStringLiteral("SETPERMISSION"), params);
    QNetworkAccessManager nam;
    const HttpSyncResponse resp = executeHttpRequest(
        nam, "PUT", url, QByteArray(), nullptr, 0, profile.ignoreSslErrors, timeoutMs);
    if (resp.statusCode < 200 || resp.statusCode >= 300 || resp.timedOut) {
        out.error = parseWebHdfsErrorMessage(resp.body, resp.statusCode, resp.errorString);
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已修改权限：%1 (%2)")).arg(normPath, perm);
    return out;
}

// ---- FTP / FTPS implementation ----

int parseEpsvPort(const QString &response) {
    static const QRegularExpression re(QStringLiteral("\\((.)\\1\\1(\\d+)\\1\\)"));
    const auto m = re.match(response);
    if (!m.hasMatch())
        return -1;
    bool ok = false;
    const int port = m.captured(2).toInt(&ok);
    if (!ok || port < 1 || port > 65535)
        return -1;
    return port;
}

RemoteFsOpResult ftpDownloadFile(const ObjectStorageProfile &profile,
                                 const QString &remotePath,
                                 const QString &localPath,
                                 const FtpTransferOptions &opts,
                                 qint64 maxBytes) {
    RemoteFsOpResult out;
    const QString cleanRemote = sanitizeFtpArg(remotePath.trimmed());
    if (cleanRemote.isEmpty() || localPath.trimmed().isEmpty()) {
        out.error = quesail::trText(QStringLiteral("无效的远程或本地文件路径"));
        return out;
    }
    if (!opts.passiveMode) {
        out.error = quesail::trText(QStringLiteral("当前仅支持被动模式（EPSV/PASV）传输"));
        return out;
    }

    QSaveFile saveFile(localPath);
    if (!saveFile.open(QIODevice::WriteOnly)) {
        out.error = quesail::trText(QStringLiteral("无法写入本地文件：%1")).arg(saveFile.errorString());
        return out;
    }

    const int timeoutMs = opts.timeoutMs > 0 ? opts.timeoutMs : 15000;
    const bool ignoreSsl = opts.ignoreSslErrors || profile.ignoreSslErrors;
    QSslSocket ctrl;
    QString ctrlHost;
    bool useTls = false;
    if (!connectAndLoginFtpEx(profile, opts, ctrl, &ctrlHost, &useTls, &out.error)) {
        saveFile.cancelWriting();
        return out;
    }

    int code = 0;
    QString text;
    if (!sendFtpCmd(ctrl, "TYPE I", timeoutMs, &code, &text) || code / 100 != 2) {
        saveFile.cancelWriting();
        out.error = quesail::trText(QStringLiteral("FTP TYPE I 失败：%1")).arg(text);
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }

    QSslSocket dataSock;
    if (!openPassiveDataSocket(ctrl, ctrlHost, useTls, ignoreSsl, timeoutMs, dataSock, &out.error)) {
        saveFile.cancelWriting();
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }

    if (!sendFtpCmd(ctrl, "RETR " + cleanRemote.toUtf8(), timeoutMs, &code, &text) ||
        (code != 150 && code != 125)) {
        saveFile.cancelWriting();
        dataSock.close();
        out.error = quesail::trText(QStringLiteral("FTP RETR 失败：%1")).arg(text);
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }

    if (useTls) {
        dataSock.startClientEncryption();
        if (!dataSock.waitForEncrypted(timeoutMs)) {
            saveFile.cancelWriting();
            dataSock.close();
            out.error = dataSock.errorString();
            sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
            return out;
        }
    }

    qint64 totalBytes = 0;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (dataSock.bytesAvailable() > 0) {
            const QByteArray chunk = dataSock.read(kTransferChunkBytes);
            if (!chunk.isEmpty()) {
                totalBytes += chunk.size();
                if (maxBytes > 0 && totalBytes > maxBytes) {
                    saveFile.cancelWriting();
                    dataSock.close();
                    out.error = quesail::trText(QStringLiteral("文件大小超出下载上限"));
                    sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
                    return out;
                }
                if (saveFile.write(chunk) != chunk.size()) {
                    saveFile.cancelWriting();
                    dataSock.close();
                    out.error = quesail::trText(QStringLiteral("写入本地文件失败"));
                    sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
                    return out;
                }
            }
            continue;
        }
        if (dataSock.state() == QAbstractSocket::UnconnectedState)
            break;
        const int rem = qMax(50, timeoutMs - int(timer.elapsed()));
        dataSock.waitForReadyRead(rem);
    }

    // Drain any buffered tail bytes after remote close.
    while (dataSock.bytesAvailable() > 0) {
        const QByteArray chunk = dataSock.read(kTransferChunkBytes);
        if (chunk.isEmpty())
            break;
        totalBytes += chunk.size();
        if (maxBytes > 0 && totalBytes > maxBytes) {
            saveFile.cancelWriting();
            dataSock.close();
            out.error = quesail::trText(QStringLiteral("文件大小超出下载上限"));
            sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
            return out;
        }
        if (saveFile.write(chunk) != chunk.size()) {
            saveFile.cancelWriting();
            dataSock.close();
            out.error = quesail::trText(QStringLiteral("写入本地文件失败"));
            sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
            return out;
        }
    }
    dataSock.close();

    if (!readFtpReply(ctrl, qMin(timeoutMs, 5000), &code, &text) || code / 100 != 2) {
        saveFile.cancelWriting();
        out.error = quesail::trText(QStringLiteral("FTP 下载未完成：%1")).arg(text);
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }

    if (!saveFile.commit()) {
        out.error = quesail::trText(QStringLiteral("提交本地文件失败：%1")).arg(saveFile.errorString());
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }

    sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
    out.ok = true;
    out.bytesTransferred = totalBytes;
    out.message = quesail::trText(QStringLiteral("已下载：%1（%2 字节）")).arg(cleanRemote).arg(totalBytes);
    return out;
}

RemoteFsOpResult ftpUploadFile(const ObjectStorageProfile &profile,
                               const QString &localPath,
                               const QString &remotePath,
                               const FtpTransferOptions &opts) {
    RemoteFsOpResult out;
    QFile file(localPath);
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
        out.error = quesail::trText(QStringLiteral("无法读取本地文件：%1")).arg(localPath);
        return out;
    }
    const QString cleanRemote = sanitizeFtpArg(remotePath.trimmed());
    if (cleanRemote.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("无效的远程文件路径"));
        return out;
    }
    if (!opts.passiveMode) {
        out.error = quesail::trText(QStringLiteral("当前仅支持被动模式（EPSV/PASV）传输"));
        return out;
    }

    const int timeoutMs = opts.timeoutMs > 0 ? opts.timeoutMs : 15000;
    const bool ignoreSsl = opts.ignoreSslErrors || profile.ignoreSslErrors;
    QSslSocket ctrl;
    QString ctrlHost;
    bool useTls = false;
    if (!connectAndLoginFtpEx(profile, opts, ctrl, &ctrlHost, &useTls, &out.error))
        return out;

    int code = 0;
    QString text;
    if (!sendFtpCmd(ctrl, "TYPE I", timeoutMs, &code, &text) || code / 100 != 2) {
        out.error = quesail::trText(QStringLiteral("FTP TYPE I 失败：%1")).arg(text);
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }

    QSslSocket dataSock;
    if (!openPassiveDataSocket(ctrl, ctrlHost, useTls, ignoreSsl, timeoutMs, dataSock, &out.error)) {
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }

    if (!sendFtpCmd(ctrl, "STOR " + cleanRemote.toUtf8(), timeoutMs, &code, &text) ||
        (code != 150 && code != 125)) {
        dataSock.close();
        out.error = quesail::trText(QStringLiteral("FTP STOR 失败：%1")).arg(text);
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }

    if (useTls) {
        dataSock.startClientEncryption();
        if (!dataSock.waitForEncrypted(timeoutMs)) {
            dataSock.close();
            out.error = dataSock.errorString();
            sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
            return out;
        }
    }

    qint64 totalBytes = 0;
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(kTransferChunkBytes);
        if (chunk.isEmpty())
            break;
        if (dataSock.write(chunk) != chunk.size() || !dataSock.waitForBytesWritten(timeoutMs)) {
            dataSock.close();
            out.error = quesail::trText(QStringLiteral("FTP 上传写入数据通道失败"));
            sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
            return out;
        }
        totalBytes += chunk.size();
    }
    dataSock.disconnectFromHost();
    if (dataSock.state() != QAbstractSocket::UnconnectedState)
        dataSock.waitForDisconnected(qMin(timeoutMs, 3000));

    if (!readFtpReply(ctrl, qMin(timeoutMs, 5000), &code, &text) || code / 100 != 2) {
        out.error = quesail::trText(QStringLiteral("FTP 上传未完成：%1")).arg(text);
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }

    sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
    out.ok = true;
    out.bytesTransferred = totalBytes;
    out.message = quesail::trText(QStringLiteral("已上传：%1（%2 字节）")).arg(cleanRemote).arg(totalBytes);
    return out;
}

RemoteFsOpResult ftpRenameEntry(const ObjectStorageProfile &profile,
                                const QString &srcPath,
                                const QString &dstPath,
                                const FtpTransferOptions &opts) {
    RemoteFsOpResult out;
    const QString cleanSrc = sanitizeFtpArg(srcPath.trimmed());
    const QString cleanDst = sanitizeFtpArg(dstPath.trimmed());
    if (cleanSrc.isEmpty() || cleanDst.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("源路径和目标路径不能为空"));
        return out;
    }
    const int timeoutMs = opts.timeoutMs > 0 ? opts.timeoutMs : 15000;
    QSslSocket ctrl;
    if (!connectAndLoginFtpEx(profile, opts, ctrl, nullptr, nullptr, &out.error))
        return out;

    int code = 0;
    QString text;
    if (!sendFtpCmd(ctrl, "RNFR " + cleanSrc.toUtf8(), timeoutMs, &code, &text) || code != 350) {
        out.error = quesail::trText(QStringLiteral("FTP RNFR 失败：%1")).arg(text);
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }
    if (!sendFtpCmd(ctrl, "RNTO " + cleanDst.toUtf8(), timeoutMs, &code, &text) || code / 100 != 2) {
        out.error = quesail::trText(QStringLiteral("FTP RNTO 失败：%1")).arg(text);
        sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
        return out;
    }
    sendFtpCmd(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已重命名为：%1")).arg(cleanDst);
    return out;
}

} // namespace quesail
