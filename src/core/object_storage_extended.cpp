// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_extended.hpp"
#include "quesail/i18n.hpp"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMessageAuthenticationCode>
#include <QRegularExpression>
#include <QSslSocket>
#include <QTcpSocket>
#include <QUrlQuery>
#include <QXmlStreamReader>
#include <algorithm>

namespace quesail {
namespace {

QString stripHostScheme(QString endpoint, bool *useTlsOut, bool *hadSchemeOut = nullptr) {
    endpoint = endpoint.trimmed();
    if (hadSchemeOut) *hadSchemeOut = false;
    if (endpoint.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
        if (useTlsOut) *useTlsOut = true;
        if (hadSchemeOut) *hadSchemeOut = true;
        endpoint = endpoint.mid(8);
    } else if (endpoint.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) {
        if (useTlsOut) *useTlsOut = false;
        if (hadSchemeOut) *hadSchemeOut = true;
        endpoint = endpoint.mid(7);
    } else if (endpoint.startsWith(QStringLiteral("ftps://"), Qt::CaseInsensitive)) {
        if (useTlsOut) *useTlsOut = true;
        if (hadSchemeOut) *hadSchemeOut = true;
        endpoint = endpoint.mid(7);
    } else if (endpoint.startsWith(QStringLiteral("ftp://"), Qt::CaseInsensitive)) {
        if (useTlsOut) *useTlsOut = false;
        if (hadSchemeOut) *hadSchemeOut = true;
        endpoint = endpoint.mid(6);
    }
    while (endpoint.endsWith(QLatin1Char('/'))) endpoint.chop(1);
    return endpoint;
}

void splitHostPort(const QString &authority, int defaultPort, QString *hostOut, int *portOut) {
    const QString cleaned = authority.section(QLatin1Char('/'), 0, 0).trimmed();
    if (cleaned.startsWith(QLatin1Char('['))) {
        const int close = cleaned.indexOf(QLatin1Char(']'));
        if (close > 0) {
            *hostOut = cleaned.mid(1, close - 1);
            if (close + 2 < cleaned.size() && cleaned.at(close + 1) == QLatin1Char(':'))
                *portOut = cleaned.mid(close + 2).toInt();
            else
                *portOut = defaultPort;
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

bool readFtpResponse(QTcpSocket &sock, int timeoutMs, int *codeOut, QString *textOut) {
    QElapsedTimer timer;
    timer.start();
    QByteArray buffer;
    QString fullText;
    int firstCode = 0;
    while (timer.elapsed() < timeoutMs) {
        const int nl = buffer.indexOf('\n');
        if (nl >= 0) {
            QByteArray line = buffer.left(nl);
            buffer.remove(0, nl + 1);
            if (line.endsWith('\r')) line.chop(1);
            const QString s = QString::fromUtf8(line);
            fullText += s + QLatin1Char('\n');
            if (line.size() >= 4 && line.at(0) >= '0' && line.at(0) <= '9' &&
                line.at(1) >= '0' && line.at(1) <= '9' && line.at(2) >= '0' && line.at(2) <= '9') {
                const int code = line.left(3).toInt();
                if (firstCode == 0) firstCode = code;
                if (line.at(3) == ' ' && code == firstCode) {
                    if (codeOut) *codeOut = code;
                    if (textOut) *textOut = fullText.trimmed();
                    return true;
                }
            }
            continue;
        }
        const int rem = qMax(50, timeoutMs - int(timer.elapsed()));
        if (!sock.waitForReadyRead(rem)) return false;
        buffer += sock.readAll();
        if (buffer.size() > 64 * 1024) return false;
    }
    return false;
}

bool sendFtpCommand(QTcpSocket &sock, const QByteArray &cmd, int timeoutMs, int *codeOut, QString *textOut) {
    sock.write(cmd + "\r\n");
    if (!sock.waitForBytesWritten(timeoutMs)) return false;
    return readFtpResponse(sock, timeoutMs, codeOut, textOut);
}

bool parsePasvEndpoint(const QString &response, QString *hostOut, int *portOut) {
    static const QRegularExpression re(QStringLiteral("\\((\\d+),(\\d+),(\\d+),(\\d+),(\\d+),(\\d+)\\)"));
    const auto m = re.match(response);
    if (!m.hasMatch()) return false;
    const int p1 = m.captured(5).toInt();
    const int p2 = m.captured(6).toInt();
    const int port = p1 * 256 + p2;
    if (port < 1 || port > 65535) return false;
    *hostOut = QStringLiteral("%1.%2.%3.%4").arg(m.captured(1), m.captured(2), m.captured(3), m.captured(4));
    *portOut = port;
    return true;
}

bool connectAndLoginFtp(const ObjectStorageProfile &profile,
                        QSslSocket &ctrl,
                        QString *bannerOut,
                        QString *errorOut,
                        int timeoutMs) {
    bool useTls = profile.useTls;
    const QString authority = stripHostScheme(profile.endpoint, &useTls);
    QString host;
    int port = 21;
    splitHostPort(authority, 21, &host, &port);
    if (host.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("请输入有效的 FTP 主机地址");
        return false;
    }
    if (profile.ignoreSslErrors) {
        QObject::connect(&ctrl, QOverload<const QList<QSslError> &>::of(&QSslSocket::sslErrors),
                         &ctrl, [&ctrl](const QList<QSslError> &) {
            ctrl.ignoreSslErrors();
        });
    }
    ctrl.connectToHost(host, quint16(port));
    if (!ctrl.waitForConnected(timeoutMs)) {
        if (errorOut) *errorOut = ctrl.errorString();
        return false;
    }
    int code = 0;
    QString text;
    if (!readFtpResponse(ctrl, timeoutMs, &code, &text) || code / 100 != 2) {
        if (errorOut) *errorOut = text.isEmpty() ? QStringLiteral("未收到有效的 FTP 欢迎响应") : text;
        return false;
    }
    if (bannerOut) *bannerOut = text;
    if (useTls) {
        if (!sendFtpCommand(ctrl, "AUTH TLS", timeoutMs, &code, &text) || code != 234) {
            if (errorOut) *errorOut = quesail::trText(QStringLiteral("FTP 服务器拒绝 AUTH TLS：%1")).arg(text);
            return false;
        }
        ctrl.startClientEncryption();
        if (!ctrl.waitForEncrypted(timeoutMs)) {
            if (errorOut) *errorOut = ctrl.errorString();
            return false;
        }
        sendFtpCommand(ctrl, "PBSZ 0", timeoutMs, &code, &text);
        sendFtpCommand(ctrl, "PROT P", timeoutMs, &code, &text);
    }
    const QString user = profile.accessKeyId.isEmpty() ? QStringLiteral("anonymous") : profile.accessKeyId;
    if (!sendFtpCommand(ctrl, "USER " + user.toUtf8(), timeoutMs, &code, &text)) {
        if (errorOut) *errorOut = QStringLiteral("FTP USER 命令超时");
        return false;
    }
    if (code == 331) {
        const QString pass = profile.secretAccessKey.isEmpty() && user == QLatin1String("anonymous")
            ? QStringLiteral("quesail@local")
            : profile.secretAccessKey;
        if (!sendFtpCommand(ctrl, "PASS " + pass.toUtf8(), timeoutMs, &code, &text) || code / 100 != 2) {
            if (errorOut) *errorOut = text.isEmpty() ? QStringLiteral("FTP 认证失败") : text;
            return false;
        }
    } else if (code / 100 != 2) {
        if (errorOut) *errorOut = text;
        return false;
    }
    return true;
}

} // namespace

SignedAzureRequest signAzureBlobRequest(const ObjectStorageProfile &profile,
                                        const QByteArray &method,
                                        const QString &container,
                                        const QString &blobName,
                                        const QMap<QString, QString> &queryParams,
                                        const QByteArray &payload,
                                        const QByteArray &contentType,
                                        const QDateTime &utcTimestamp) {
    SignedAzureRequest out;
    bool useTls = profile.useTls;
    const QString host = stripHostScheme(profile.endpoint, &useTls);
    const QString account = profile.accessKeyId.trimmed().isEmpty()
        ? host.section(QLatin1Char('.'), 0, 0)
        : profile.accessKeyId.trimmed();
    QString path = QStringLiteral("/");
    if (!container.trimmed().isEmpty()) {
        path += QString::fromLatin1(QUrl::toPercentEncoding(container.trimmed()));
        QString key = blobName;
        while (key.startsWith(QLatin1Char('/'))) key.remove(0, 1);
        if (!key.isEmpty())
            path += QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(key, "/"));
    }

    QUrl url;
    url.setScheme(useTls ? QStringLiteral("https") : QStringLiteral("http"));
    url.setHost(host.section(QLatin1Char(':'), 0, 0));
    if (host.contains(QLatin1Char(':')))
        url.setPort(host.section(QLatin1Char(':'), -1).toInt());
    url.setPath(path);

    QUrlQuery uq;
    for (auto it = queryParams.cbegin(); it != queryParams.cend(); ++it)
        uq.addQueryItem(it.key(), it.value());

    // SAS token support (sessionToken starts with "sv=" or "?sv=").
    const QString sas = profile.sessionToken.trimmed();
    if (!sas.isEmpty()) {
        const QString cleanSas = sas.startsWith(QLatin1Char('?')) ? sas.mid(1) : sas;
        QUrlQuery sasQuery(cleanSas);
        for (const auto &pair : sasQuery.queryItems(QUrl::FullyEncoded))
            uq.addQueryItem(pair.first, pair.second);
        url.setQuery(uq);
        out.url = url;
        out.headers.insert("x-ms-version", "2023-11-03");
        if (!contentType.isEmpty()) out.headers.insert("Content-Type", contentType);
        return out;
    }

    url.setQuery(uq);
    out.url = url;

    const QDateTime ts = utcTimestamp.isValid() ? utcTimestamp.toUTC() : QDateTime::currentDateTimeUtc();
    const QByteArray xMsDate = QLocale::c().toString(ts, QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'")).toUtf8();
    const QByteArray xMsVersion = "2023-11-03";
    const QByteArray contentLength = payload.isEmpty() ? QByteArray() : QByteArray::number(payload.size());

    out.headers.insert("x-ms-date", xMsDate);
    out.headers.insert("x-ms-version", xMsVersion);
    if (!contentType.isEmpty()) out.headers.insert("Content-Type", contentType);
    if (!contentLength.isEmpty()) out.headers.insert("Content-Length", contentLength);

    QByteArray canonHeaders = "x-ms-date:" + xMsDate + "\nx-ms-version:" + xMsVersion + "\n";
    QByteArray canonResource = "/" + account.toUtf8() + path.toUtf8();
    QStringList paramKeys = queryParams.keys();
    std::sort(paramKeys.begin(), paramKeys.end(), [](const QString &a, const QString &b) {
        return a.toLower() < b.toLower();
    });
    for (const QString &k : paramKeys)
        canonResource += "\n" + k.toLower().toUtf8() + ":" + queryParams.value(k).toUtf8();

    const QByteArray stringToSign =
        method.toUpper() + "\n" + // VERB
        "\n" +                    // Content-Encoding
        "\n" +                    // Content-Language
        contentLength + "\n" +    // Content-Length
        "\n" +                    // Content-MD5
        contentType + "\n" +      // Content-Type
        "\n" +                    // Date
        "\n" +                    // If-Modified-Since
        "\n" +                    // If-Match
        "\n" +                    // If-None-Match
        "\n" +                    // If-Unmodified-Since
        "\n" +                    // Range
        canonHeaders +
        canonResource;

    const QByteArray decodedKey = QByteArray::fromBase64(profile.secretAccessKey.toUtf8());
    const QByteArray signature =
        QMessageAuthenticationCode::hash(stringToSign, decodedKey, QCryptographicHash::Sha256).toBase64();
    out.headers.insert("Authorization", "SharedKey " + account.toUtf8() + ":" + signature);
    return out;
}

QVector<ObjectStorageBucket> parseAzureContainersXml(const QByteArray &xml) {
    QVector<ObjectStorageBucket> out;
    QXmlStreamReader r(xml);
    ObjectStorageBucket cur;
    bool inContainer = false;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement()) {
            const auto name = r.name();
            if (name == QLatin1String("Container")) {
                cur = {};
                inContainer = true;
            } else if (inContainer && name == QLatin1String("Name")) {
                cur.name = r.readElementText().trimmed();
            } else if (inContainer && name == QLatin1String("Last-Modified")) {
                cur.createdAt = r.readElementText().trimmed();
            }
        } else if (r.isEndElement() && r.name() == QLatin1String("Container")) {
            if (!cur.name.isEmpty()) out.append(cur);
            inContainer = false;
        }
    }
    return out;
}

QVector<ObjectStorageEntry> parseAzureBlobsXml(const QByteArray &xml, const QString &prefix) {
    QVector<ObjectStorageEntry> out;
    QXmlStreamReader r(xml);
    ObjectStorageEntry cur;
    bool inBlob = false;
    bool inBlobPrefix = false;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement()) {
            const auto name = r.name();
            if (name == QLatin1String("BlobPrefix")) {
                cur = {};
                cur.folder = true;
                inBlobPrefix = true;
            } else if (name == QLatin1String("Blob")) {
                cur = {};
                cur.folder = false;
                inBlob = true;
            } else if ((inBlob || inBlobPrefix) && name == QLatin1String("Name")) {
                cur.key = r.readElementText();
                QString display = cur.key;
                if (!prefix.isEmpty() && display.startsWith(prefix)) display.remove(0, prefix.size());
                if (display.endsWith(QLatin1Char('/'))) display.chop(1);
                cur.displayName = display;
            } else if (inBlob && name == QLatin1String("Content-Length")) {
                cur.size = r.readElementText().trimmed().toLongLong();
            } else if (inBlob && name == QLatin1String("Etag")) {
                cur.etag = r.readElementText().trimmed();
            } else if (inBlob && name == QLatin1String("AccessTier")) {
                cur.storageClass = r.readElementText().trimmed();
            } else if (inBlob && name == QLatin1String("Last-Modified")) {
                cur.lastModified = r.readElementText().trimmed();
            }
        } else if (r.isEndElement()) {
            if (inBlobPrefix && r.name() == QLatin1String("BlobPrefix")) {
                if (!cur.key.isEmpty()) out.append(cur);
                inBlobPrefix = false;
            } else if (inBlob && r.name() == QLatin1String("Blob")) {
                if (!cur.key.isEmpty()) out.append(cur);
                inBlob = false;
            }
        }
    }
    return out;
}

QUrl buildWebHdfsUrl(const ObjectStorageProfile &profile,
                     const QString &path,
                     const QString &operation,
                     const QMap<QString, QString> &extraParams) {
    bool useTls = profile.useTls;
    const QString authority = stripHostScheme(profile.endpoint, &useTls);
    QString host;
    int port = 9870;
    splitHostPort(authority, 9870, &host, &port);

    QString normPath = path.trimmed();
    if (!normPath.startsWith(QLatin1Char('/'))) normPath.prepend(QLatin1Char('/'));

    QUrl url;
    url.setScheme(useTls ? QStringLiteral("https") : QStringLiteral("http"));
    url.setHost(host);
    url.setPort(port);
    url.setPath(QStringLiteral("/webhdfs/v1") + normPath);

    QUrlQuery q;
    q.addQueryItem(QStringLiteral("op"), operation.trimmed().toUpper());
    if (!profile.accessKeyId.trimmed().isEmpty())
        q.addQueryItem(QStringLiteral("user.name"), profile.accessKeyId.trimmed());
    for (auto it = extraParams.cbegin(); it != extraParams.cend(); ++it)
        q.addQueryItem(it.key(), it.value());
    url.setQuery(q);
    return url;
}

QVector<ObjectStorageEntry> parseWebHdfsListStatusJson(const QByteArray &json, const QString &parentPath) {
    QVector<ObjectStorageEntry> out;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject()) return out;
    const QJsonArray arr = doc.object()
        .value(QStringLiteral("FileStatuses")).toObject()
        .value(QStringLiteral("FileStatus")).toArray();
    QString base = parentPath.trimmed();
    if (!base.startsWith(QLatin1Char('/'))) base.prepend(QLatin1Char('/'));
    if (!base.endsWith(QLatin1Char('/'))) base.append(QLatin1Char('/'));

    out.reserve(int(arr.size()));
    for (const auto &v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject obj = v.toObject();
        const QString suffix = obj.value(QStringLiteral("pathSuffix")).toString();
        const bool isDir = obj.value(QStringLiteral("type")).toString() == QLatin1String("DIRECTORY");
        ObjectStorageEntry e;
        e.displayName = suffix;
        e.folder = isDir;
        e.key = base + suffix + (isDir ? QStringLiteral("/") : QString{});
        e.size = obj.value(QStringLiteral("length")).toVariant().toLongLong();
        const qint64 modMs = obj.value(QStringLiteral("modificationTime")).toVariant().toLongLong();
        if (modMs > 0) e.lastModified = QDateTime::fromMSecsSinceEpoch(modMs, Qt::UTC).toString(Qt::ISODate);
        e.storageClass = obj.value(QStringLiteral("permission")).toString();
        out.append(std::move(e));
    }
    return out;
}

QVector<FtpListEntry> parseFtpMlsdOutput(const QByteArray &data) {
    QVector<FtpListEntry> out;
    const QStringList lines = QString::fromUtf8(data).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString line : lines) {
        line = line.trimmed();
        const int sp = line.indexOf(QLatin1Char(' '));
        if (sp <= 0) continue;
        const QString factsPart = line.left(sp);
        const QString name = line.mid(sp + 1);
        if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..")) continue;
        FtpListEntry entry;
        entry.name = name;
        for (const QString &fact : factsPart.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            const int eq = fact.indexOf(QLatin1Char('='));
            if (eq <= 0) continue;
            const QString k = fact.left(eq).toLower();
            const QString v = fact.mid(eq + 1);
            if (k == QLatin1String("type")) {
                entry.isDirectory = (v.compare(QStringLiteral("dir"), Qt::CaseInsensitive) == 0);
            } else if (k == QLatin1String("size")) {
                entry.sizeBytes = v.toLongLong();
            } else if (k == QLatin1String("modify") && v.size() >= 14) {
                entry.lastModified = QDateTime::fromString(v.left(14), QStringLiteral("yyyyMMddHHmmss"));
            }
        }
        out.append(std::move(entry));
    }
    return out;
}

QVector<FtpListEntry> parseFtpListOutput(const QByteArray &data) {
    QVector<FtpListEntry> out;
    static const QRegularExpression unixRe(
        QStringLiteral("^([d\\-l])[rwxstST\\-]{9}\\s+\\d+\\s+\\S+\\s+\\S+\\s+(\\d+)\\s+(\\w{3}\\s+\\d{1,2}\\s+[\\d:]+)\\s+(.+)$"));
    const QStringList lines = QString::fromUtf8(data).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
        const auto m = unixRe.match(line);
        if (!m.hasMatch()) continue;
        const QString name = m.captured(4).trimmed();
        if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..")) continue;
        FtpListEntry entry;
        entry.isDirectory = (m.captured(1) == QLatin1String("d"));
        entry.sizeBytes = m.captured(2).toLongLong();
        entry.name = name;
        out.append(std::move(entry));
    }
    return out;
}

bool testFtpConnection(const ObjectStorageProfile &profile,
                       QString *bannerOut,
                       QString *errorOut,
                       int timeoutMs) {
    QSslSocket ctrl;
    if (!connectAndLoginFtp(profile, ctrl, bannerOut, errorOut, timeoutMs))
        return false;
    int code = 0;
    QString text;
    sendFtpCommand(ctrl, "QUIT", qMin(timeoutMs, 2000), &code, &text);
    return true;
}

QVector<ObjectStorageEntry> listFtpDirectory(const ObjectStorageProfile &profile,
                                             const QString &path,
                                             QString *errorOut,
                                             int maxEntries,
                                             int timeoutMs) {
    QVector<ObjectStorageEntry> out;
    QSslSocket ctrl;
    if (!connectAndLoginFtp(profile, ctrl, nullptr, errorOut, timeoutMs))
        return out;

    int code = 0;
    QString text;
    sendFtpCommand(ctrl, "TYPE I", timeoutMs, &code, &text);
    if (!sendFtpCommand(ctrl, "PASV", timeoutMs, &code, &text) || code != 227) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("FTP PASV 失败：%1")).arg(text);
        return out;
    }
    QString dataHost;
    int dataPort = 0;
    if (!parsePasvEndpoint(text, &dataHost, &dataPort)) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("无法解析 FTP PASV 地址：%1")).arg(text);
        return out;
    }
    QTcpSocket dataSock;
    dataSock.connectToHost(dataHost, quint16(dataPort));
    if (!dataSock.waitForConnected(timeoutMs)) {
        if (errorOut) *errorOut = dataSock.errorString();
        return out;
    }
    const QString cleanPath = path.trimmed().isEmpty() ? QStringLiteral("/") : path.trimmed();
    bool usedMlsd = true;
    if (!sendFtpCommand(ctrl, "MLSD " + cleanPath.toUtf8(), timeoutMs, &code, &text) ||
        (code != 150 && code != 125)) {
        usedMlsd = false;
        if (!sendFtpCommand(ctrl, "LIST " + cleanPath.toUtf8(), timeoutMs, &code, &text) ||
            (code != 150 && code != 125)) {
            if (errorOut) *errorOut = quesail::trText(QStringLiteral("FTP 列目录失败：%1")).arg(text);
            return out;
        }
    }
    QByteArray raw;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs && raw.size() < 4 * 1024 * 1024) {
        if (!dataSock.waitForReadyRead(qMax(100, timeoutMs - int(timer.elapsed())))) break;
        raw += dataSock.readAll();
    }
    dataSock.close();
    readFtpResponse(ctrl, qMin(timeoutMs, 3000), &code, &text);
    sendFtpCommand(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);

    const auto parsed = usedMlsd ? parseFtpMlsdOutput(raw) : parseFtpListOutput(raw);
    QString prefix = cleanPath;
    if (!prefix.endsWith(QLatin1Char('/'))) prefix.append(QLatin1Char('/'));
    const int cap = qMin(int(parsed.size()), qMax(1, maxEntries));
    for (int i = 0; i < cap; ++i) {
        const auto &e = parsed.at(i);
        ObjectStorageEntry oe;
        oe.displayName = e.name;
        oe.folder = e.isDirectory;
        oe.key = prefix + e.name + (e.isDirectory ? QStringLiteral("/") : QString{});
        oe.size = e.sizeBytes;
        oe.lastModified = e.lastModified.isValid() ? e.lastModified.toUTC().toString(Qt::ISODate) : QString{};
        out.append(std::move(oe));
    }
    return out;
}

bool makeFtpDirectory(const ObjectStorageProfile &profile,
                      const QString &path,
                      QString *errorOut,
                      int timeoutMs) {
    QSslSocket ctrl;
    if (!connectAndLoginFtp(profile, ctrl, nullptr, errorOut, timeoutMs))
        return false;
    int code = 0;
    QString text;
    const bool ok = sendFtpCommand(ctrl, "MKD " + path.toUtf8(), timeoutMs, &code, &text) && code / 100 == 2;
    if (!ok && errorOut) *errorOut = text;
    sendFtpCommand(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
    return ok;
}

bool deleteFtpEntry(const ObjectStorageProfile &profile,
                    const QString &path,
                    bool isDirectory,
                    QString *errorOut,
                    int timeoutMs) {
    QSslSocket ctrl;
    if (!connectAndLoginFtp(profile, ctrl, nullptr, errorOut, timeoutMs))
        return false;
    int code = 0;
    QString text;
    const QByteArray cmd = (isDirectory ? QByteArrayLiteral("RMD ") : QByteArrayLiteral("DELE ")) + path.toUtf8();
    const bool ok = sendFtpCommand(ctrl, cmd, timeoutMs, &code, &text) && code / 100 == 2;
    if (!ok && errorOut) *errorOut = text;
    sendFtpCommand(ctrl, "QUIT", qMin(timeoutMs, 1500), &code, &text);
    return ok;
}

} // namespace quesail
