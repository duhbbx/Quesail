// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/lakehouse_ai_workbench.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTimer>
#include <QUrl>

#include <algorithm>

namespace quesail {
namespace {

constexpr int kNessieDefaultPort = 19120;
constexpr int kLanceMaxTraversalDepth = 6;
constexpr int kLanceMaxVisitedDirs = 4000;
constexpr int kLanceMaxFilesPerTable = 50000;
constexpr int kMaxNessieRecords = 500;

QString stripTrailingSlashes(QString value) {
    while (value.endsWith(QLatin1Char('/'))) {
        value.chop(1);
    }
    return value;
}

QByteArray encodePathSegment(const QString &value) {
    return QUrl::toPercentEncoding(value);
}

QString formatHostForUrl(const QString &host) {
    const QString trimmed = host.trimmed();
    if (trimmed.contains(QLatin1Char(':')) && !trimmed.startsWith(QLatin1Char('['))) {
        return QLatin1Char('[') + trimmed + QLatin1Char(']');
    }
    return trimmed;
}

struct HttpResponse {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    bool truncated = false;
    QString error;
};

HttpResponse nessieHttpRequest(const ConnectionProfile &profile,
                               const QByteArray &method,
                               const QString &urlText,
                               const QByteArray &requestBody = {},
                               const QByteArray &contentType = {}) {
    HttpResponse res;
    const QUrl url(urlText);
    if (!url.isValid() || url.host().isEmpty()) {
        res.error = quesail::trText(QStringLiteral("无效的 Nessie 服务端点 URL"));
        return res;
    }

    QNetworkAccessManager nam;
    if (profile.proxy.type == ConnectionProxyType::None) {
        nam.setProxy(QNetworkProxy::NoProxy);
    } else {
        const QNetworkProxy::ProxyType proxyType =
            profile.proxy.type == ConnectionProxyType::Socks5
                ? QNetworkProxy::Socks5Proxy
                : QNetworkProxy::HttpProxy;
        nam.setProxy(QNetworkProxy(proxyType,
                                   profile.proxy.host.trimmed(),
                                   quint16(qBound(1, profile.proxy.port, 65535)),
                                   profile.proxy.user,
                                   profile.proxy.password));
    }

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail/Nessie"));
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json, */*"));
    if (!contentType.isEmpty()) {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QString::fromLatin1(contentType));
    }

    // Credentials remain strictly in memory for this single HTTP request.
    if (!profile.user.isEmpty()) {
        const QByteArray token =
            (profile.user + QLatin1Char(':') + profile.password).toUtf8().toBase64();
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Basic ") + token);
    } else if (!profile.password.isEmpty()) {
        req.setRawHeader(QByteArrayLiteral("Authorization"),
                         QByteArrayLiteral("Bearer ") + profile.password.toUtf8());
    }

    const bool useHttps = url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
    const bool skipTlsVerify = useHttps && (profile.ssl.verification == SslVerification::Encryption);
    if (useHttps) {
        QSslConfiguration sslCfg = QSslConfiguration::defaultConfiguration();
        sslCfg.setProtocol(QSsl::TlsV1_2OrLater);
        sslCfg.setPeerVerifyMode(skipTlsVerify ? QSslSocket::VerifyNone : QSslSocket::VerifyPeer);
        if (!profile.ssl.caFile.trimmed().isEmpty()) {
            const auto certs = QSslCertificate::fromPath(profile.ssl.caFile.trimmed(), QSsl::Pem);
            if (!certs.isEmpty()) {
                sslCfg.setCaCertificates(certs);
            }
        }
        req.setSslConfiguration(sslCfg);
    }

    const int timeoutMs = profile.advanced.connectTimeout > 0
        ? qBound(3000, profile.advanced.connectTimeout * 1000, kNessieHttpTimeoutMs)
        : kNessieHttpTimeoutMs;

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;
    bool overflowed = false;

    QNetworkReply *reply = nullptr;
    if (method == QByteArrayLiteral("POST")) {
        reply = nam.post(req, requestBody);
    } else {
        reply = nam.get(req);
    }

    if (skipTlsVerify) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply,
                         [reply](const QList<QSslError> &) { reply->ignoreSslErrors(); });
    }

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        const qint64 remaining = kNessieMaxReplyBytes - qint64(res.body.size());
        if (remaining <= 0) {
            overflowed = true;
            res.truncated = true;
            reply->abort();
            return;
        }
        const QByteArray chunk = reply->read(remaining + 1);
        if (qint64(chunk.size()) > remaining) {
            res.body.append(chunk.left(int(remaining)));
            overflowed = true;
            res.truncated = true;
            reply->abort();
        } else {
            res.body.append(chunk);
        }
    });

    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    timer.start(timeoutMs);
    loop.exec();
    timer.stop();

    if (!overflowed && reply->bytesAvailable() > 0) {
        const qint64 remaining = kNessieMaxReplyBytes - qint64(res.body.size());
        if (remaining > 0) {
            res.body.append(reply->read(remaining));
        } else {
            res.truncated = true;
            overflowed = true;
        }
    }

    res.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    reply->deleteLater();

    if (timedOut) {
        res.error = quesail::trText(QStringLiteral("Nessie 请求超时（%1 秒）"))
                        .arg(qMax(1, timeoutMs / 1000));
        return res;
    }
    if (overflowed) {
        res.error = quesail::trText(QStringLiteral("Nessie 响应体超过 %1 MB 上限，已截断"))
                        .arg(kNessieMaxReplyBytes / (1024 * 1024));
        return res;
    }
    if (res.statusCode == 401 || res.statusCode == 403) {
        res.error = quesail::trText(QStringLiteral("Nessie 认证失败（HTTP %1），请检查凭证或令牌"))
                        .arg(res.statusCode);
        return res;
    }
    if (res.statusCode >= 400) {
        QString detail;
        const QJsonDocument errDoc = QJsonDocument::fromJson(res.body);
        if (errDoc.isObject()) {
            const QJsonObject obj = errDoc.object();
            detail = obj.value(QStringLiteral("message")).toString().trimmed();
            if (detail.isEmpty()) {
                detail = obj.value(QStringLiteral("error")).toString().trimmed();
            }
        }
        if (detail.isEmpty()) {
            detail = QString::fromUtf8(res.body.left(512)).trimmed();
        }
        if (detail.isEmpty()) {
            res.error = quesail::trText(QStringLiteral("Nessie 请求失败（HTTP %1）"))
                            .arg(res.statusCode);
        } else {
            res.error = quesail::trText(QStringLiteral("Nessie 请求失败（HTTP %1）：%2"))
                            .arg(res.statusCode)
                            .arg(detail);
        }
        return res;
    }
    if (netErr != QNetworkReply::NoError && res.statusCode == 0) {
        res.error = quesail::trText(QStringLiteral("连接 Nessie 服务失败：%1")).arg(netErrStr);
        return res;
    }
    res.ok = true;
    return res;
}

bool compareManifestNames(const QString &a, const QString &b) {
    const QString stemA = a.endsWith(QStringLiteral(".manifest"), Qt::CaseInsensitive)
        ? a.left(a.size() - 9)
        : a;
    const QString stemB = b.endsWith(QStringLiteral(".manifest"), Qt::CaseInsensitive)
        ? b.left(b.size() - 9)
        : b;
    bool okA = false;
    bool okB = false;
    const qint64 numA = stemA.toLongLong(&okA);
    const qint64 numB = stemB.toLongLong(&okB);
    if (okA && okB && numA != numB) {
        return numA < numB;
    }
    return QString::compare(a, b, Qt::CaseInsensitive) < 0;
}

LanceTableInfo inspectLanceTable(const QFileInfo &tableDirInfo) {
    LanceTableInfo info;
    info.path = QDir::cleanPath(tableDirInfo.absoluteFilePath());
    const QString dirName = tableDirInfo.fileName();
    if (dirName.endsWith(QStringLiteral(".lance"), Qt::CaseInsensitive) && dirName.size() > 6) {
        info.name = dirName.left(dirName.size() - 6);
    } else {
        info.name = dirName;
    }
    info.modifiedAt = tableDirInfo.lastModified();

    const QDir tableDir(info.path);

    // Count _versions/*.manifest and identify latest manifest.
    const QDir versionsDir(tableDir.filePath(QStringLiteral("_versions")));
    if (versionsDir.exists()) {
        const QFileInfoList manifests = versionsDir.entryInfoList(
            QStringList{QStringLiteral("*.manifest")}, QDir::Files | QDir::NoSymLinks);
        info.versionCount = int(manifests.size());
        for (int i = 0; i < int(manifests.size()); ++i) {
            const QFileInfo &mf = manifests.at(i);
            const QString fname = mf.fileName();
            if (info.latestManifest.isEmpty() || compareManifestNames(info.latestManifest, fname)) {
                info.latestManifest = fname;
            }
            if (mf.lastModified().isValid() &&
                (!info.modifiedAt.isValid() || mf.lastModified() > info.modifiedAt)) {
                info.modifiedAt = mf.lastModified();
            }
        }
    }

    // Count data/*.lance fragment files.
    const QDir dataDir(tableDir.filePath(QStringLiteral("data")));
    if (dataDir.exists()) {
        const QFileInfoList frags = dataDir.entryInfoList(
            QStringList{QStringLiteral("*.lance")}, QDir::Files | QDir::NoSymLinks);
        info.fragmentCount = int(frags.size());
    }

    // Count _indices/* entries (subdirectories or index files).
    const QDir indicesDir(tableDir.filePath(QStringLiteral("_indices")));
    if (indicesDir.exists()) {
        const QFileInfoList idxEntries = indicesDir.entryInfoList(
            QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        info.indexCount = int(idxEntries.size());
    }

    // Sum file sizes within the table directory (bounded).
    int scannedFiles = 0;
    QDirIterator it(info.path,
                    QDir::Files | QDir::NoSymLinks,
                    QDirIterator::Subdirectories);
    while (it.hasNext() && scannedFiles < kLanceMaxFilesPerTable) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        info.totalBytes += qMax<qint64>(0, fi.size());
        if (fi.lastModified().isValid() &&
            (!info.modifiedAt.isValid() || fi.lastModified() > info.modifiedAt)) {
            info.modifiedAt = fi.lastModified();
        }
        ++scannedFiles;
    }

    return info;
}

void scanLanceRecursive(const QString &dirPath,
                        int depth,
                        int maxTables,
                        int &visitedDirs,
                        QVector<LanceTableInfo> &outTables) {
    if (depth > kLanceMaxTraversalDepth || visitedDirs >= kLanceMaxVisitedDirs ||
        int(outTables.size()) >= maxTables) {
        return;
    }
    ++visitedDirs;

    const QDir dir(dirPath);
    const QFileInfoList entries = dir.entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name);
    for (int i = 0; i < int(entries.size()); ++i) {
        if (int(outTables.size()) >= maxTables || visitedDirs >= kLanceMaxVisitedDirs) {
            return;
        }
        const QFileInfo &entry = entries.at(i);
        const QString name = entry.fileName();
        if (name.endsWith(QStringLiteral(".lance"), Qt::CaseInsensitive)) {
            outTables.append(inspectLanceTable(entry));
            // Do not recurse into a `.lance` table directory.
            continue;
        }
        if (name.startsWith(QLatin1Char('.'))) {
            continue;
        }
        scanLanceRecursive(entry.absoluteFilePath(), depth + 1, maxTables, visitedDirs, outTables);
    }
}

QString escapeSqlSingleQuoted(QString path) {
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    path.replace(QLatin1Char('\''), QStringLiteral("''"));
    return path;
}

QString escapePythonString(QString path) {
    path.replace(QLatin1Char('\\'), QStringLiteral("/"));
    path.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return path;
}

QString extractParentDirForPython(const QString &tablePath) {
    const QFileInfo fi(tablePath);
    QString parent = QDir::cleanPath(fi.absolutePath());
    if (parent.isEmpty()) {
        parent = QStringLiteral(".");
    }
    return parent;
}

} // namespace

// ---------------------------------------------------------------------------
// Project Nessie
// ---------------------------------------------------------------------------

QString buildNessieBaseUrl(const ConnectionProfile &profile) {
    QString host = profile.host.trimmed();
    if (host.isEmpty()) {
        host = QStringLiteral("127.0.0.1");
    }

    const QString schemeDefault = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    QString base;
    if (host.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) ||
        host.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
        base = stripTrailingSlashes(host);
    } else {
        const QUrl parsed(schemeDefault + QStringLiteral("://") + host);
        const bool looksLikeHostWithPort =
            host.contains(QLatin1Char(':')) &&
            !host.startsWith(QLatin1Char('[')) &&
            host.count(QLatin1Char(':')) == 1 &&
            parsed.port() > 0;
        const bool looksLikeBracketedIpv6WithPort =
            host.startsWith(QLatin1Char('[')) && host.contains(QStringLiteral("]:"));
        const bool hasSlash = host.contains(QLatin1Char('/'));

        if (looksLikeHostWithPort || looksLikeBracketedIpv6WithPort || hasSlash) {
            base = stripTrailingSlashes(schemeDefault + QStringLiteral("://") + host);
        } else {
            const int port = profile.port > 0 ? profile.port : kNessieDefaultPort;
            base = QStringLiteral("%1://%2:%3")
                       .arg(schemeDefault, formatHostForUrl(host))
                       .arg(port);
        }
    }

    if (base.endsWith(QStringLiteral("/api/v2"), Qt::CaseInsensitive)) {
        base.chop(7);
    } else if (base.endsWith(QStringLiteral("/api/v1"), Qt::CaseInsensitive)) {
        base.chop(7);
    }
    return stripTrailingSlashes(base);
}

QVector<NessieReference> parseNessieReferencesJson(const QByteArray &json) {
    QVector<NessieReference> out;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    QJsonArray arr;
    if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("references")).toArray();
    } else if (doc.isArray()) {
        arr = doc.array();
    } else {
        return out;
    }

    out.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()) && i < kMaxNessieRecords; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        NessieReference ref;
        ref.type = obj.value(QStringLiteral("type")).toString().trimmed();
        ref.name = obj.value(QStringLiteral("name")).toString().trimmed();
        ref.hash = obj.value(QStringLiteral("hash")).toString().trimmed();
        if (!ref.name.isEmpty()) {
            out.append(ref);
        }
    }
    return out;
}

QVector<NessieEntry> parseNessieEntriesJson(const QByteArray &json) {
    QVector<NessieEntry> out;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    QJsonArray arr;
    if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("entries")).toArray();
    } else if (doc.isArray()) {
        arr = doc.array();
    } else {
        return out;
    }

    out.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()) && i < kMaxNessieRecords; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        NessieEntry entry;
        entry.type = obj.value(QStringLiteral("type")).toString().trimmed();

        const QJsonValue nameVal = obj.value(QStringLiteral("name"));
        if (nameVal.isObject()) {
            const QJsonArray elems = nameVal.toObject().value(QStringLiteral("elements")).toArray();
            for (int j = 0; j < int(elems.size()); ++j) {
                const QString elem = elems.at(j).toString();
                if (!elem.isEmpty()) {
                    entry.elements.append(elem);
                }
            }
            entry.name = entry.elements.join(QLatin1Char('.'));
        } else if (nameVal.isString()) {
            entry.name = nameVal.toString().trimmed();
            if (!entry.name.isEmpty()) {
                entry.elements = entry.name.split(QLatin1Char('.'), Qt::SkipEmptyParts);
            }
        }

        const QJsonObject contentObj = obj.value(QStringLiteral("content")).toObject();
        entry.metadataLocation = contentObj.value(QStringLiteral("metadataLocation")).toString().trimmed();
        if (entry.metadataLocation.isEmpty()) {
            entry.metadataLocation = obj.value(QStringLiteral("metadataLocation")).toString().trimmed();
        }
        if (entry.name.isEmpty() && entry.elements.isEmpty()) {
            continue;
        }
        out.append(entry);
    }
    return out;
}

QVector<NessieCommit> parseNessieHistoryJson(const QByteArray &json) {
    QVector<NessieCommit> out;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    QJsonArray arr;
    if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("logEntries")).toArray();
    } else if (doc.isArray()) {
        arr = doc.array();
    } else {
        return out;
    }

    out.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()) && i < kMaxNessieRecords; ++i) {
        const QJsonObject entryObj = arr.at(i).toObject();
        const QJsonObject meta = entryObj.contains(QStringLiteral("commitMeta"))
            ? entryObj.value(QStringLiteral("commitMeta")).toObject()
            : entryObj;

        NessieCommit commit;
        commit.hash = meta.value(QStringLiteral("hash")).toString().trimmed();
        commit.author = meta.value(QStringLiteral("author")).toString().trimmed();
        if (commit.author.isEmpty()) {
            const QJsonArray authors = meta.value(QStringLiteral("authors")).toArray();
            QStringList names;
            for (int j = 0; j < int(authors.size()); ++j) {
                const QString a = authors.at(j).toString().trimmed();
                if (!a.isEmpty()) {
                    names.append(a);
                }
            }
            commit.author = names.join(QStringLiteral(", "));
        }
        commit.committer = meta.value(QStringLiteral("committer")).toString().trimmed();
        commit.message = meta.value(QStringLiteral("message")).toString().trimmed();
        commit.commitTime = meta.value(QStringLiteral("commitTime")).toString().trimmed();
        if (!commit.hash.isEmpty() || !commit.message.isEmpty()) {
            out.append(commit);
        }
    }
    return out;
}

NessieOpResult testNessieConnection(const ConnectionProfile &profile) {
    NessieOpResult result;
    const QString url = buildNessieBaseUrl(profile) + QStringLiteral("/api/v2/config");
    const HttpResponse res = nessieHttpRequest(profile, QByteArrayLiteral("GET"), url);
    if (!res.ok) {
        result.error = res.error;
        return result;
    }
    result.ok = true;
    const QJsonDocument doc = QJsonDocument::fromJson(res.body);
    if (doc.isObject()) {
        const QJsonObject obj = doc.object();
        const QString defaultBranch = obj.value(QStringLiteral("defaultBranch")).toString().trimmed();
        if (!defaultBranch.isEmpty()) {
            result.message = quesail::trText(QStringLiteral("已连接 Nessie（默认分支：%1）"))
                                 .arg(defaultBranch);
            return result;
        }
    }
    result.message = quesail::trText(QStringLiteral("已连接 Project Nessie"));
    return result;
}

QVector<NessieReference> listNessieReferences(const ConnectionProfile &profile,
                                              QString *error) {
    const QString url = buildNessieBaseUrl(profile) + QStringLiteral("/api/v2/trees");
    const HttpResponse res = nessieHttpRequest(profile, QByteArrayLiteral("GET"), url);
    if (!res.ok) {
        if (error) {
            *error = res.error;
        }
        return {};
    }
    if (error) {
        error->clear();
    }
    return parseNessieReferencesJson(res.body);
}

QVector<NessieEntry> listNessieEntries(const ConnectionProfile &profile,
                                       const QString &ref,
                                       QString *error) {
    const QString cleanRef = ref.trimmed();
    if (cleanRef.isEmpty()) {
        if (error) {
            *error = quesail::trText(QStringLiteral("请先选择分支或标签"));
        }
        return {};
    }
    const QString url = buildNessieBaseUrl(profile) +
                        QStringLiteral("/api/v2/trees/") +
                        QString::fromLatin1(encodePathSegment(cleanRef)) +
                        QStringLiteral("/entries");
    const HttpResponse res = nessieHttpRequest(profile, QByteArrayLiteral("GET"), url);
    if (!res.ok) {
        if (error) {
            *error = res.error;
        }
        return {};
    }
    if (error) {
        error->clear();
    }
    return parseNessieEntriesJson(res.body);
}

QVector<NessieCommit> listNessieCommits(const ConnectionProfile &profile,
                                        const QString &ref,
                                        int maxRecords,
                                        QString *error) {
    const QString cleanRef = ref.trimmed();
    if (cleanRef.isEmpty()) {
        if (error) {
            *error = quesail::trText(QStringLiteral("请先选择分支或标签"));
        }
        return {};
    }
    const int boundedLimit = qBound(1, maxRecords, kMaxNessieRecords);
    const QString url = buildNessieBaseUrl(profile) +
                        QStringLiteral("/api/v2/trees/") +
                        QString::fromLatin1(encodePathSegment(cleanRef)) +
                        QStringLiteral("/history?max-records=%1").arg(boundedLimit);
    const HttpResponse res = nessieHttpRequest(profile, QByteArrayLiteral("GET"), url);
    if (!res.ok) {
        if (error) {
            *error = res.error;
        }
        return {};
    }
    if (error) {
        error->clear();
    }
    return parseNessieHistoryJson(res.body);
}

NessieOpResult createNessieReference(const ConnectionProfile &profile,
                                     const QString &name,
                                     const QString &sourceRef,
                                     const QString &sourceHash,
                                     bool isTag) {
    NessieOpResult result;
    const QString cleanName = name.trimmed();
    const QString cleanSource = sourceRef.trimmed();
    if (cleanName.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("引用名称不能为空"));
        return result;
    }
    if (cleanSource.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("源分支或标签不能为空"));
        return result;
    }

    const QString typeStr = isTag ? QStringLiteral("TAG") : QStringLiteral("BRANCH");
    const QString url = buildNessieBaseUrl(profile) +
                        QStringLiteral("/api/v2/trees?name=%1&type=%2")
                            .arg(QString::fromLatin1(encodePathSegment(cleanName)), typeStr);

    // Nessie v2 POST /api/v2/trees expects the source reference descriptor as the JSON body.
    QJsonObject bodyObj;
    bodyObj.insert(QStringLiteral("type"), QStringLiteral("BRANCH"));
    bodyObj.insert(QStringLiteral("name"), cleanSource);
    const QString cleanHash = sourceHash.trimmed();
    if (!cleanHash.isEmpty()) {
        bodyObj.insert(QStringLiteral("hash"), cleanHash);
    }
    const QByteArray payload = QJsonDocument(bodyObj).toJson(QJsonDocument::Compact);

    const HttpResponse res = nessieHttpRequest(profile,
                                               QByteArrayLiteral("POST"),
                                               url,
                                               payload,
                                               QByteArrayLiteral("application/json"));
    if (!res.ok) {
        result.error = res.error;
        return result;
    }
    result.ok = true;
    result.message = quesail::trText(QStringLiteral("已创建 %1：%2"))
                         .arg(isTag ? quesail::trText(QStringLiteral("标签"))
                                    : quesail::trText(QStringLiteral("分支")),
                              cleanName);
    return result;
}

// ---------------------------------------------------------------------------
// LanceDB
// ---------------------------------------------------------------------------

LanceScanResult scanLanceDbDirectory(const QString &rootPath, int maxTables) {
    LanceScanResult result;
    const QString trimmed = rootPath.trimmed();
    if (trimmed.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("未指定 LanceDB 数据目录"));
        return result;
    }

    const QFileInfo rootInfo(trimmed);
    result.rootPath = QDir::cleanPath(rootInfo.absoluteFilePath());
    if (!rootInfo.exists() || !rootInfo.isDir()) {
        result.error = quesail::trText(QStringLiteral("目录不存在或不可访问：%1")).arg(result.rootPath);
        return result;
    }

    const int boundedMax = qBound(1, maxTables, kLanceMaxTablesLimit);
    if (rootInfo.fileName().endsWith(QStringLiteral(".lance"), Qt::CaseInsensitive)) {
        result.tables.append(inspectLanceTable(rootInfo));
        return result;
    }

    int visitedDirs = 0;
    scanLanceRecursive(result.rootPath, 0, boundedMax, visitedDirs, result.tables);

    std::sort(result.tables.begin(), result.tables.end(),
              [](const LanceTableInfo &a, const LanceTableInfo &b) {
                  return QString::compare(a.name, b.name, Qt::CaseInsensitive) < 0;
              });
    return result;
}

QString buildLanceDbDuckDbSnippet(const LanceTableInfo &table) {
    const QString escapedPath = escapeSqlSingleQuoted(table.path);
    const QString globPath = escapedPath + QStringLiteral("/data/*.lance");
    return quesail::trText(QStringLiteral(
               "-- DuckDB 读取 LanceDB 表分片示例\n"
               "-- 需先确认环境已安装对应 Lance / Parquet 扩展或使用 Lance 导出\n"
               "INSTALL lance FROM community;\n"
               "LOAD lance;\n"
               "SELECT * FROM '%1' LIMIT 50;\n"
               "-- 数据分片目录：%2"))
        .arg(escapedPath, globPath);
}

QString buildLanceDbPythonSnippet(const LanceTableInfo &table) {
    const QString dbUri = escapePythonString(extractParentDirForPython(table.path));
    const QString tblName = escapePythonString(table.name);
    return quesail::trText(QStringLiteral(
               "# Python LanceDB 读取表与检索示例\n"
               "import lancedb\n"
               "\n"
               "db = lancedb.connect(\"%1\")\n"
               "tbl = db.open_table(\"%2\")\n"
               "print(tbl.schema)\n"
               "df = tbl.to_pandas()\n"
               "print(df.head(20))"))
        .arg(dbUri, tblName);
}

// ---------------------------------------------------------------------------
// FalkorDB
// ---------------------------------------------------------------------------

bool detectFalkorDbFromInfo(const QString &infoText, QString *versionOut) {
    if (versionOut) {
        versionOut->clear();
    }
    if (infoText.isEmpty()) {
        return false;
    }

    const QString lower = infoText.toLower();
    const bool hasMarker = lower.contains(QStringLiteral("falkordb")) ||
                           lower.contains(QStringLiteral("module:name=graph")) ||
                           lower.contains(QStringLiteral("graph_version:"));
    if (!hasMarker) {
        return false;
    }

    if (versionOut) {
        const QRegularExpression falkorVerRe(
            QStringLiteral("(?im)^\\s*falkordb_version\\s*:\\s*([^\\r\\n\\s]+)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m1 = falkorVerRe.match(infoText);
        if (m1.hasMatch()) {
            *versionOut = m1.captured(1).trimmed();
            return true;
        }

        const QRegularExpression moduleVerRe(
            QStringLiteral("(?im)^\\s*module\\s*:\\s*name\\s*=\\s*graph[^\\r\\n]*?\\bver\\s*=\\s*([^,\\r\\n\\s]+)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m2 = moduleVerRe.match(infoText);
        if (m2.hasMatch()) {
            *versionOut = m2.captured(1).trimmed();
            return true;
        }

        const QRegularExpression graphVerRe(
            QStringLiteral("(?im)^\\s*graph_version\\s*:\\s*([^\\r\\n\\s]+)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m3 = graphVerRe.match(infoText);
        if (m3.hasMatch()) {
            *versionOut = m3.captured(1).trimmed();
            return true;
        }

        const QRegularExpression redisVerRe(
            QStringLiteral("(?im)^\\s*redis_version\\s*:\\s*([^\\r\\n\\s]+)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m4 = redisVerRe.match(infoText);
        if (m4.hasMatch()) {
            *versionOut = m4.captured(1).trimmed();
        }
    }
    return true;
}

QStringList buildFalkorGraphQueryArgs(const QString &graphName,
                                      const QString &cypher,
                                      bool readOnly) {
    return QStringList{
        readOnly ? QStringLiteral("GRAPH.RO_QUERY") : QStringLiteral("GRAPH.QUERY"),
        graphName,
        cypher,
        QStringLiteral("--compact")
    };
}

QString formatFalkorCypherSnippet(const QString &label) {
    const QString clean = label.trimmed();
    if (clean.isEmpty()) {
        return QStringLiteral("MATCH (n) RETURN n LIMIT 25;");
    }
    const QRegularExpression simpleId(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    if (simpleId.match(clean).hasMatch()) {
        return QStringLiteral("MATCH (n:%1) RETURN n LIMIT 25;").arg(clean);
    }
    QString escaped = clean;
    escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QStringLiteral("MATCH (n:`%1`) RETURN n LIMIT 25;").arg(escaped);
}

} // namespace quesail
