// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "object_storage_dialogs.hpp"
#include "object_storage_inspector.hpp"
#include "object_storage_pane.hpp"
#include "object_storage_transfer.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/infra_connection.hpp"
#include "quesail/object_storage.hpp"

#include <QAbstractItemModel>
#include <QApplication>
#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QImage>
#include <QItemSelectionModel>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QToolButton>
#include <QTreeView>
#include <QUrlQuery>
#include <QtTest/QtTest>

namespace {

struct MockHttpRequest {
    QByteArray method;
    QByteArray target;
    QString path;
    QMap<QString, QString> query;
    QMap<QByteArray, QByteArray> headers;
    QByteArray body;
};

struct MockMultipartState {
    QString bucket;
    QString key;
    QMap<int, QByteArray> parts;
};

class MockS3Server final : public QObject {
    Q_OBJECT
public:
    explicit MockS3Server(QObject *parent = nullptr) : QObject(parent) {
        server_ = new QTcpServer(this);
        connect(server_, &QTcpServer::newConnection, this, &MockS3Server::acceptClients);
    }

    bool start() {
        return server_->listen(QHostAddress::LocalHost, 0);
    }

    quint16 port() const { return server_->serverPort(); }
    QString endpoint() const { return QStringLiteral("127.0.0.1:%1").arg(port()); }

    void seedBucket(const QString &bucket) {
        if (!buckets_.contains(bucket))
            buckets_.append(bucket);
    }

    void seedObject(const QString &bucket, const QString &key, const QByteArray &data,
                    const QByteArray &contentType = QByteArrayLiteral("application/octet-stream")) {
        seedBucket(bucket);
        objects_.insert(bucket + QLatin1Char('/') + key, data);
        contentTypes_.insert(bucket + QLatin1Char('/') + key, contentType);
    }

    QByteArray objectData(const QString &bucket, const QString &key) const {
        return objects_.value(bucket + QLatin1Char('/') + key);
    }

    bool hasObject(const QString &bucket, const QString &key) const {
        return objects_.contains(bucket + QLatin1Char('/') + key);
    }

    int abortCount = 0;
    int lastMultipartParts = 0;
    QByteArray lastAuthorization;
    QByteArray lastSecurityToken;
    QByteArray lastContentMd5;

private:
    void acceptClients() {
        while (auto *sock = server_->nextPendingConnection()) {
            connect(sock, &QTcpSocket::readyRead, this, [this, sock] { readClient(sock); });
            connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        }
    }

    void readClient(QTcpSocket *sock) {
        QByteArray &buf = buffers_[sock];
        buf.append(sock->readAll());

        const int headerEnd = buf.indexOf("\r\n\r\n");
        if (headerEnd < 0)
            return;

        const QByteArray headerBlock = buf.left(headerEnd);
        const QList<QByteArray> lines = headerBlock.split('\n');
        if (lines.isEmpty())
            return;

        const QList<QByteArray> reqLine = lines.first().trimmed().split(' ');
        if (reqLine.size() < 2)
            return;

        MockHttpRequest req;
        req.method = reqLine.at(0).trimmed().toUpper();
        req.target = reqLine.at(1).trimmed();

        qint64 contentLength = 0;
        for (int i = 1; i < int(lines.size()); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            const int colon = line.indexOf(':');
            if (colon <= 0) continue;
            const QByteArray key = line.left(colon).trimmed().toLower();
            const QByteArray val = line.mid(colon + 1).trimmed();
            req.headers.insert(key, val);
            if (key == "content-length")
                contentLength = val.toLongLong();
        }

        if (buf.size() < headerEnd + 4 + contentLength)
            return;

        req.body = buf.mid(headerEnd + 4, int(contentLength));
        buf.remove(0, headerEnd + 4 + int(contentLength));

        const QUrl targetUrl(QStringLiteral("http://localhost") + QString::fromUtf8(req.target));
        req.path = QUrl::fromPercentEncoding(targetUrl.path(QUrl::FullyEncoded).toUtf8());
        const QUrlQuery uq(targetUrl);
        for (const auto &pair : uq.queryItems(QUrl::FullyDecoded))
            req.query.insert(pair.first, pair.second);

        lastAuthorization = req.headers.value("authorization");
        lastSecurityToken = req.headers.value("x-amz-security-token");
        lastContentMd5 = req.headers.value("content-md5");

        handleRequest(sock, req);
    }

    static void sendResponse(QTcpSocket *sock, int status, const QByteArray &reason,
                             const QByteArray &body,
                             const QByteArray &contentType = QByteArrayLiteral("application/xml"),
                             const QList<QPair<QByteArray, QByteArray>> &extra = {}) {
        QByteArray resp;
        resp += "HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\n";
        resp += "Content-Type: " + contentType + "\r\n";
        resp += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        resp += "Connection: close\r\n";
        for (const auto &h : extra)
            resp += h.first + ": " + h.second + "\r\n";
        resp += "\r\n";
        resp += body;
        sock->write(resp);
        sock->flush();
        sock->disconnectFromHost();
    }

    void handleRequest(QTcpSocket *sock, const MockHttpRequest &req) {
        QString trimmed = req.path;
        if (trimmed.startsWith('/'))
            trimmed = trimmed.mid(1);
        const int slash = trimmed.indexOf('/');
        const QString bucket = slash < 0 ? trimmed : trimmed.left(slash);
        const QString key = slash < 0 ? QString{} : trimmed.mid(slash + 1);

        // ListBuckets: GET /
        if (req.method == "GET" && bucket.isEmpty()) {
            QByteArray xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ListAllMyBucketsResult><Buckets>";
            for (const QString &b : buckets_) {
                xml += "<Bucket><Name>" + b.toUtf8() + "</Name><CreationDate>2026-01-01T00:00:00Z</CreationDate></Bucket>";
            }
            xml += "</Buckets></ListAllMyBucketsResult>";
            sendResponse(sock, 200, "OK", xml);
            return;
        }

        // CreateBucket: PUT /bucket
        if (req.method == "PUT" && !bucket.isEmpty() && key.isEmpty() && req.query.isEmpty()) {
            seedBucket(bucket);
            sendResponse(sock, 200, "OK", {});
            return;
        }

        // ListObjectsV2: GET /bucket?list-type=2
        if (req.method == "GET" && !bucket.isEmpty() && key.isEmpty() && req.query.contains(QStringLiteral("list-type"))) {
            const QString prefix = req.query.value(QStringLiteral("prefix"));
            const QString delimiter = req.query.value(QStringLiteral("delimiter"));
            const QString token = req.query.value(QStringLiteral("continuation-token"));
            QStringList matched;
            const QString bp = bucket + QLatin1Char('/');
            for (auto it = objects_.cbegin(); it != objects_.cend(); ++it) {
                if (!it.key().startsWith(bp)) continue;
                const QString objKey = it.key().mid(int(bp.size()));
                if (!prefix.isEmpty() && !objKey.startsWith(prefix)) continue;
                matched.append(objKey);
            }
            matched.sort();

            QByteArray xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ListBucketResult>";
            xml += "<Name>" + bucket.toUtf8() + "</Name>";
            xml += "<IsTruncated>false</IsTruncated>";
            Q_UNUSED(token);
            QStringList seenPrefixes;
            for (const QString &objKey : matched) {
                if (!delimiter.isEmpty()) {
                    const QString rel = objKey.mid(int(prefix.size()));
                    const int dIdx = rel.indexOf(delimiter);
                    if (dIdx >= 0) {
                        const QString cp = prefix + rel.left(dIdx + int(delimiter.size()));
                        if (!seenPrefixes.contains(cp)) {
                            seenPrefixes.append(cp);
                            xml += "<CommonPrefixes><Prefix>" + cp.toUtf8() + "</Prefix></CommonPrefixes>";
                        }
                        continue;
                    }
                }
                const int sz = int(objects_.value(bp + objKey).size());
                xml += "<Contents><Key>" + objKey.toUtf8() + "</Key>"
                       "<LastModified>2026-12-01T08:00:00Z</LastModified>"
                       "<ETag>\"mock-etag\"</ETag>"
                       "<StorageClass>STANDARD</StorageClass>"
                       "<Size>" + QByteArray::number(sz) + "</Size></Contents>";
            }
            xml += "</ListBucketResult>";
            sendResponse(sock, 200, "OK", xml);
            return;
        }

        // Batch Delete: POST /bucket?delete
        if (req.method == "POST" && !bucket.isEmpty() && key.isEmpty() && req.query.contains(QStringLiteral("delete"))) {
            sendResponse(sock, 200, "OK", "<DeleteResult></DeleteResult>");
            return;
        }

        // Multipart initiate: POST /bucket/key?uploads
        if (req.method == "POST" && req.query.contains(QStringLiteral("uploads"))) {
            const QString id = QStringLiteral("mp-%1").arg(++nextMultipartId_);
            multiparts_.insert(id, MockMultipartState{bucket, key, {}});
            const QByteArray xml = "<InitiateMultipartUploadResult><Bucket>" + bucket.toUtf8() +
                                   "</Bucket><Key>" + key.toUtf8() +
                                   "</Key><UploadId>" + id.toUtf8() + "</UploadId></InitiateMultipartUploadResult>";
            sendResponse(sock, 200, "OK", xml);
            return;
        }

        // Multipart upload part: PUT /bucket/key?partNumber=N&uploadId=ID
        if (req.method == "PUT" && req.query.contains(QStringLiteral("uploadId")) && req.query.contains(QStringLiteral("partNumber"))) {
            const QString id = req.query.value(QStringLiteral("uploadId"));
            const int partNo = req.query.value(QStringLiteral("partNumber")).toInt();
            multiparts_[id].parts.insert(partNo, req.body);
            const QByteArray md5 = QCryptographicHash::hash(req.body, QCryptographicHash::Md5).toHex();
            sendResponse(sock, 200, "OK", {}, QByteArrayLiteral("application/xml"),
                         {{QByteArrayLiteral("ETag"), "\"" + md5 + "\""}});
            return;
        }

        // Multipart complete: POST /bucket/key?uploadId=ID
        if (req.method == "POST" && req.query.contains(QStringLiteral("uploadId"))) {
            const QString id = req.query.value(QStringLiteral("uploadId"));
            if (!multiparts_.contains(id)) {
                sendResponse(sock, 404, "Not Found", "<Error><Code>NoSuchUpload</Code><Message>missing</Message></Error>");
                return;
            }
            const auto st = multiparts_.take(id);
            QByteArray combined;
            lastMultipartParts = int(st.parts.size());
            for (auto it = st.parts.cbegin(); it != st.parts.cend(); ++it)
                combined.append(it.value());
            objects_.insert(st.bucket + QLatin1Char('/') + st.key, combined);
            sendResponse(sock, 200, "OK", "<CompleteMultipartUploadResult><ETag>\"mp-done\"</ETag></CompleteMultipartUploadResult>");
            return;
        }

        // Multipart abort: DELETE /bucket/key?uploadId=ID
        if (req.method == "DELETE" && req.query.contains(QStringLiteral("uploadId"))) {
            ++abortCount;
            multiparts_.remove(req.query.value(QStringLiteral("uploadId")));
            sendResponse(sock, 204, "No Content", {});
            return;
        }

        // Tagging GET/PUT
        if (req.query.contains(QStringLiteral("tagging"))) {
            if (req.method == "GET") {
                sendResponse(sock, 200, "OK", quesail::buildS3TaggingXml(tags_.value(bucket + QLatin1Char('/') + key)));
            } else {
                tags_.insert(bucket + QLatin1Char('/') + key, quesail::parseS3TaggingXml(req.body));
                sendResponse(sock, 204, "No Content", {});
            }
            return;
        }

        // ACL GET/PUT
        if (req.query.contains(QStringLiteral("acl"))) {
            if (req.method == "GET") {
                sendResponse(sock, 200, "OK",
                             "<AccessControlPolicy><Owner><DisplayName>tester</DisplayName></Owner>"
                             "<AccessControlList><Grant><Grantee><DisplayName>tester</DisplayName></Grantee>"
                             "<Permission>FULL_CONTROL</Permission></Grant></AccessControlList></AccessControlPolicy>");
            } else {
                sendResponse(sock, 200, "OK", {});
            }
            return;
        }

        // Versions GET
        if (req.query.contains(QStringLiteral("versions"))) {
            sendResponse(sock, 200, "OK", "<ListVersionsResult></ListVersionsResult>");
            return;
        }

        // Single Object PUT / GET / HEAD / DELETE
        const QString fullKey = bucket + QLatin1Char('/') + key;
        if (req.method == "PUT" && !key.isEmpty()) {
            seedBucket(bucket);
            objects_.insert(fullKey, req.body);
            contentTypes_.insert(fullKey, req.headers.value("content-type", "application/octet-stream"));
            sendResponse(sock, 200, "OK", {}, QByteArrayLiteral("application/xml"),
                         {{QByteArrayLiteral("ETag"), "\"put-etag\""}});
            return;
        }
        if (req.method == "HEAD" && !key.isEmpty()) {
            if (!objects_.contains(fullKey)) {
                sendResponse(sock, 404, "Not Found", {});
                return;
            }
            const QByteArray data = objects_.value(fullKey);
            const QByteArray ct = contentTypes_.value(fullKey, "application/octet-stream");
            sendResponse(sock, 200, "OK", {}, ct,
                         {{QByteArrayLiteral("ETag"), "\"head-etag\""},
                          {QByteArrayLiteral("x-amz-storage-class"), QByteArrayLiteral("STANDARD")},
                          {QByteArrayLiteral("x-amz-meta-owner"), QByteArrayLiteral("quesail")}});
            Q_UNUSED(data);
            return;
        }
        if (req.method == "GET" && !key.isEmpty()) {
            if (!objects_.contains(fullKey)) {
                sendResponse(sock, 404, "Not Found",
                             "<Error><Code>NoSuchKey</Code><Message>Key not found</Message></Error>");
                return;
            }
            const QByteArray data = objects_.value(fullKey);
            const QByteArray ct = contentTypes_.value(fullKey, "application/octet-stream");
            sendResponse(sock, 200, "OK", data, ct,
                         {{QByteArrayLiteral("ETag"), "\"get-etag\""}});
            return;
        }
        if (req.method == "DELETE" && !key.isEmpty()) {
            objects_.remove(fullKey);
            sendResponse(sock, 204, "No Content", {});
            return;
        }

        sendResponse(sock, 404, "Not Found", "<Error><Code>NotImplemented</Code></Error>");
    }

    QTcpServer *server_ = nullptr;
    QHash<QTcpSocket *, QByteArray> buffers_;
    QStringList buckets_;
    QHash<QString, QByteArray> objects_;
    QHash<QString, QByteArray> contentTypes_;
    QHash<QString, QMap<QString, QString>> tags_;
    QHash<QString, MockMultipartState> multiparts_;
    int nextMultipartId_ = 0;
};

quesail::ConnectionProfile makeMockConnection(quesail::DatabaseKind kind, const QString &endpoint) {
    quesail::ConnectionProfile p;
    p.id = QStringLiteral("mock-") + quesail::databaseKindKey(kind);
    p.name = quesail::databaseKindName(kind);
    p.driver = kind;
    const int colon = endpoint.lastIndexOf(QLatin1Char(':'));
    p.host = colon > 0 ? endpoint.left(colon) : endpoint;
    p.port = colon > 0 ? endpoint.mid(colon + 1).toInt() : 9000;
    p.tls = false;
    p.objectStorage.region = QStringLiteral("us-east-1");
    p.objectStorage.pathStyle = true;
    p.objectStorage.ignoreSslErrors = false;
    p.user = QStringLiteral("AKIA_MOCK_ID");
    p.password = QStringLiteral("MOCK_SECRET_KEY");
    return p;
}

} // namespace

class ObjectStorageTest final : public QObject {
    Q_OBJECT

private slots:
    void allTenProvidersMetadataAndDefaults();
    void profileJsonNeverPersistsSecrets();
    void sigV4SigningPresignAndUrls();
    void xmlParsersAndBuilders();
    void mockServerConnectionAndCatalog();
    void transferManagerSingleMultipartAndDownload();
    void paneUiListsObjectsAndPreviewsTextAndImage();
};

void ObjectStorageTest::allTenProvidersMetadataAndDefaults() {
    const auto providers = quesail::allObjectStorageProviders();
    QCOMPARE(int(providers.size()), 21);

    const auto drivers = quesail::objectStorageDriverInfos();
    QCOMPARE(int(drivers.size()), 21);

    for (const auto p : providers) {
        const QString key = quesail::objectStorageProviderKey(p);
        QVERIFY(!key.isEmpty());
        QCOMPARE(quesail::objectStorageProviderFromKey(key), p);
        QVERIFY(!quesail::objectStorageProviderName(p).isEmpty());
        QVERIFY(!quesail::objectStorageDefaultRegion(p).isEmpty());
        QVERIFY(!quesail::objectStorageDefaultEndpointHint(p).isEmpty());
        QVERIFY(quesail::objectStorageDefaultPort(p) > 0);
        const auto caps = quesail::objectStorageProviderCapabilities(p);
        if (p != quesail::ObjectStorageProvider::WebDav &&
            p != quesail::ObjectStorageProvider::WebHdfs &&
            p != quesail::ObjectStorageProvider::Ftp &&
            p != quesail::ObjectStorageProvider::Smb &&
            p != quesail::ObjectStorageProvider::Sftp)
            QVERIFY(caps.multipart);
    }

    QCOMPARE(quesail::objectStorageDefaultPort(quesail::ObjectStorageProvider::MinIo), 9000);
    QCOMPARE(quesail::objectStorageDefaultPort(quesail::ObjectStorageProvider::RustFs), 9000);
    QCOMPARE(quesail::objectStorageDefaultPort(quesail::ObjectStorageProvider::CephRgw), 7480);
    QVERIFY(!quesail::objectStorageDefaultTls(quesail::ObjectStorageProvider::MinIo));
    QVERIFY(quesail::objectStorageDefaultPathStyle(quesail::ObjectStorageProvider::RustFs));
    QVERIFY(quesail::objectStorageDefaultPathStyle(quesail::ObjectStorageProvider::CephRgw));
    QVERIFY(!quesail::objectStorageRegionPresets(quesail::ObjectStorageProvider::AliyunOss).isEmpty());
    QVERIFY(!quesail::objectStorageRegionPresets(quesail::ObjectStorageProvider::QiniuKodo).isEmpty());
    QVERIFY(!quesail::objectStorageRegionPresets(quesail::ObjectStorageProvider::AmazonS3).isEmpty());
    QVERIFY(!quesail::objectStorageRegionPresets(quesail::ObjectStorageProvider::HuaweiObs).isEmpty());

    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::MinIo));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::RustFs));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::CephRgw));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::HuaweiObs));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::CloudflareR2));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::CustomS3));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::AzureBlob));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::GoogleCloudStorage));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::WebHdfs));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::Ftp));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::Smb));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::Sftp));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::BackblazeB2));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::Wasabi));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::BaiduBos));
    QVERIFY(quesail::isObjectStorage(quesail::DatabaseKind::JdOss));
}

void ObjectStorageTest::profileJsonNeverPersistsSecrets() {
    quesail::ObjectStorageProfile p;
    p.id = QStringLiteral("p1");
    p.name = QStringLiteral("MinIO Local");
    p.provider = quesail::ObjectStorageProvider::RustFs;
    p.endpoint = QStringLiteral("127.0.0.1:9000");
    p.region = QStringLiteral("us-east-1");
    p.bucket = QStringLiteral("assets");
    p.customDomain = QStringLiteral("cdn.example.com");
    p.accessKeyId = QStringLiteral("AK_TEST");
    p.secretAccessKey = QStringLiteral("SUPER_SECRET_SHOULD_NOT_SAVE");
    p.sessionToken = QStringLiteral("STS_TOKEN_SHOULD_NOT_SAVE");
    p.pathStyle = true;
    p.useTls = false;
    p.ignoreSslErrors = true;

    const QJsonObject json = quesail::objectStorageProfileJson(p);
    const QByteArray raw = QJsonDocument(json).toJson(QJsonDocument::Compact);
    QVERIFY(!raw.contains("SUPER_SECRET_SHOULD_NOT_SAVE"));
    QVERIFY(!raw.contains("STS_TOKEN_SHOULD_NOT_SAVE"));

    const auto loaded = quesail::readObjectStorageProfile(json);
    QCOMPARE(loaded.provider, quesail::ObjectStorageProvider::RustFs);
    QCOMPARE(loaded.customDomain, QStringLiteral("cdn.example.com"));
    QVERIFY(loaded.ignoreSslErrors);
    QVERIFY(loaded.secretAccessKey.isEmpty());
    QVERIFY(loaded.sessionToken.isEmpty());
}

void ObjectStorageTest::sigV4SigningPresignAndUrls() {
    quesail::ObjectStorageProfile p;
    p.provider = quesail::ObjectStorageProvider::AmazonS3;
    p.endpoint = QStringLiteral("s3.us-east-1.amazonaws.com");
    p.region = QStringLiteral("us-east-1");
    p.accessKeyId = QStringLiteral("AKIAEXAMPLE");
    p.secretAccessKey = QStringLiteral("SECRETEXAMPLE");
    p.sessionToken = QStringLiteral("TOKEN123");
    p.pathStyle = false;
    p.useTls = true;
    p.customDomain = QStringLiteral("https://cdn.example.org");

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const QDateTime ts(QDate(2026, 12, 1), QTime(8, 0, 0), QTimeZone::UTC);
#else
    const QDateTime ts(QDate(2026, 12, 1), QTime(8, 0, 0), Qt::UTC);
#endif
    QMap<QByteArray, QByteArray> extra;
    extra.insert(QByteArrayLiteral("x-amz-acl"), QByteArrayLiteral("public-read"));
    const auto signedReq = quesail::signS3Request(p, "PUT", QStringLiteral("my-bucket"),
                                                  QStringLiteral("docs/测试 文件.txt"), {},
                                                  QByteArrayLiteral("hello"),
                                                  QByteArrayLiteral("text/plain"),
                                                  ts, extra, true);
    QVERIFY(signedReq.url.host().startsWith(QStringLiteral("my-bucket.")));
    QVERIFY(signedReq.headers.contains("authorization"));
    QCOMPARE(signedReq.headers.value("x-amz-content-sha256"), QByteArrayLiteral("UNSIGNED-PAYLOAD"));
    QCOMPARE(signedReq.headers.value("x-amz-security-token"), QByteArrayLiteral("TOKEN123"));
    QCOMPARE(signedReq.headers.value("x-amz-acl"), QByteArrayLiteral("public-read"));

    const QUrl presignGet = quesail::presignS3Url(p, "GET", QStringLiteral("my-bucket"),
                                                  QStringLiteral("docs/a.png"), 9999999, {}, ts);
    QVERIFY(presignGet.query().contains(QStringLiteral("X-Amz-Expires=604800")));
    QVERIFY(presignGet.query().contains(QStringLiteral("X-Amz-Signature=")));

    const QUrl presignPut = quesail::presignS3Url(p, "PUT", QStringLiteral("my-bucket"),
                                                  QStringLiteral("up.bin"), 0, {}, ts);
    QVERIFY(presignPut.query().contains(QStringLiteral("X-Amz-Expires=1")));

    QCOMPARE(quesail::buildObjectPublicUrl(p, QStringLiteral("my-bucket"), QStringLiteral("img/a.png")),
             QStringLiteral("https://cdn.example.org/img/a.png"));
    QCOMPARE(quesail::buildS3Uri(QStringLiteral("my-bucket"), QStringLiteral("img/a.png")),
             QStringLiteral("s3://my-bucket/img/a.png"));
    QCOMPARE(quesail::buildS3CopySourceHeader(QStringLiteral("b"), QStringLiteral("dir/a b.txt")),
             QByteArrayLiteral("/b/dir/a%20b.txt"));
    QCOMPARE(quesail::guessObjectContentType(QStringLiteral("a.json")), QByteArrayLiteral("application/json; charset=utf-8"));
    QVERIFY(quesail::isValidS3BucketName(QStringLiteral("valid-bucket-01")));
    QVERIFY(!quesail::isValidS3BucketName(QStringLiteral("INVALID_BUCKET")));
    QVERIFY(!quesail::isValidS3BucketName(QStringLiteral("ab")));
}

void ObjectStorageTest::xmlParsersAndBuilders() {
    const auto list = quesail::parseS3ListObjectsV2Xml(
        "<ListBucketResult><IsTruncated>true</IsTruncated>"
        "<NextContinuationToken>tok-2</NextContinuationToken>"
        "<CommonPrefixes><Prefix>logs/2026/</Prefix></CommonPrefixes>"
        "<Contents><Key>logs/app.log</Key><Size>42</Size><StorageClass>GLACIER</StorageClass>"
        "<ETag>\"abc\"</ETag><LastModified>2026-12-01T00:00:00Z</LastModified></Contents></ListBucketResult>",
        QStringLiteral("logs/"));
    QVERIFY(list.truncated);
    QCOMPARE(list.nextContinuationToken, QStringLiteral("tok-2"));
    QCOMPARE(int(list.entries.size()), 2);
    QCOMPARE(list.entries.at(1).storageClass, QStringLiteral("GLACIER"));

    const auto err = quesail::parseS3ErrorXml(
        "<Error><Code>AccessDenied</Code><Message>Denied</Message><RequestId>req-1</RequestId></Error>");
    QCOMPARE(err.code, QStringLiteral("AccessDenied"));
    QCOMPARE(err.requestId, QStringLiteral("req-1"));
    QVERIFY(err.friendlySummary().contains(QStringLiteral("AccessDenied")));

    const auto meta = quesail::parseS3HeadHeaders({
        {QByteArrayLiteral("Content-Length"), QByteArrayLiteral("128")},
        {QByteArrayLiteral("Content-Type"), QByteArrayLiteral("image/png")},
        {QByteArrayLiteral("x-amz-storage-class"), QByteArrayLiteral("IA")},
        {QByteArrayLiteral("x-amz-meta-team"), QByteArrayLiteral("core")}
    });
    QCOMPARE(meta.contentLength, 128LL);
    QCOMPARE(meta.storageClass, QStringLiteral("IA"));
    QCOMPARE(meta.userMetadata.value(QStringLiteral("team")), QStringLiteral("core"));

    const QMap<QString, QString> tags{{QStringLiteral("env"), QStringLiteral("prod")}};
    QCOMPARE(quesail::parseS3TaggingXml(quesail::buildS3TaggingXml(tags)), tags);

    QCOMPARE(quesail::parseS3VersioningXml("<VersioningConfiguration><Status>Enabled</Status></VersioningConfiguration>"),
             quesail::BucketVersioningState::Enabled);
    QVERIFY(quesail::buildS3VersioningXml(false).contains("Suspended"));
    QVERIFY(quesail::buildS3CreateBucketXml(QStringLiteral("cn-hangzhou")).contains("cn-hangzhou"));

    QByteArray md5;
    const QByteArray delXml = quesail::buildS3DeleteObjectsXml({QStringLiteral("a.txt"), QStringLiteral("b.txt")}, &md5);
    QVERIFY(delXml.contains("<Key>a.txt</Key>"));
    QVERIFY(!md5.isEmpty());
    const auto delRes = quesail::parseS3DeleteObjectsResultXml(
        "<DeleteResult><Deleted><Key>a.txt</Key></Deleted>"
        "<Error><Key>b.txt</Key><Message>nope</Message></Error></DeleteResult>");
    QCOMPARE(delRes.deleted, QStringList{QStringLiteral("a.txt")});
    QCOMPARE(int(delRes.errors.size()), 1);

    const auto versions = quesail::parseS3ObjectVersionsXml(
        "<ListVersionsResult><Version><Key>a.txt</Key><VersionId>v2</VersionId><IsLatest>true</IsLatest><Size>10</Size></Version>"
        "<DeleteMarker><Key>a.txt</Key><VersionId>v1</VersionId><IsLatest>false</IsLatest></DeleteMarker></ListVersionsResult>");
    QCOMPARE(int(versions.size()), 2);
    QVERIFY(versions.at(0).isLatest);
    QVERIFY(versions.at(1).deleteMarker);

    QCOMPARE(quesail::parseS3InitiateMultipartXml("<InitiateMultipartUploadResult><UploadId>u-9</UploadId></InitiateMultipartUploadResult>"),
             QStringLiteral("u-9"));
    const QByteArray compXml = quesail::buildS3CompleteMultipartXml({{1, QStringLiteral("\"e1\"")}, {2, QStringLiteral("\"e2\"")}});
    QVERIFY(compXml.contains("<PartNumber>2</PartNumber>"));
    const auto uploads = quesail::parseS3ListMultipartUploadsXml(
        "<ListMultipartUploadsResult><Upload><Key>big.bin</Key><UploadId>u-9</UploadId><Initiated>t0</Initiated></Upload></ListMultipartUploadsResult>");
    QCOMPARE(int(uploads.size()), 1);
    QVERIFY(quesail::defaultBucketPolicyTemplate(QStringLiteral("b1"), true).contains("s3:GetObject"));
    QVERIFY(quesail::defaultBucketCorsXmlTemplate().contains("CORSConfiguration"));
}

void ObjectStorageTest::mockServerConnectionAndCatalog() {
    MockS3Server server;
    QVERIFY(server.start());
    server.seedBucket(QStringLiteral("demo-bucket"));
    server.seedObject(QStringLiteral("demo-bucket"), QStringLiteral("hello.txt"), QByteArrayLiteral("hi"), "text/plain");

    const QVector<quesail::DatabaseKind> kinds = {
        quesail::DatabaseKind::MinIo,
        quesail::DatabaseKind::RustFs,
        quesail::DatabaseKind::CephRgw,
        quesail::DatabaseKind::HuaweiObs,
        quesail::DatabaseKind::CloudflareR2,
        quesail::DatabaseKind::CustomS3,
        quesail::DatabaseKind::QiniuKodo,
        quesail::DatabaseKind::AliyunOss,
        quesail::DatabaseKind::AmazonS3
    };
    for (const auto kind : kinds) {
        const auto profile = makeMockConnection(kind, server.endpoint());
        const auto outcome = quesail::testInfraConnection(profile);
        QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
        quesail::CatalogNode root;
        root.kind = QStringLiteral("connection");
        const auto catalog = quesail::loadInfraCatalog(profile, root);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        QVERIFY(!catalog.nodes.isEmpty());
        QCOMPARE(catalog.nodes.first().name, QStringLiteral("demo-bucket"));
    }
}

void ObjectStorageTest::transferManagerSingleMultipartAndDownload() {
    MockS3Server server;
    QVERIFY(server.start());
    server.seedBucket(QStringLiteral("xfer"));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString smallPath = tmp.filePath(QStringLiteral("small.txt"));
    const QByteArray smallBytes("hello-single-put");
    {
        QFile f(smallPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(smallBytes);
    }

    const QString bigPath = tmp.filePath(QStringLiteral("big.bin"));
    QByteArray bigBytes(80 * 1024, 'A');
    for (int i = 0; i < int(bigBytes.size()); ++i)
        bigBytes[i] = char('A' + (i % 26));
    {
        QFile f(bigPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(bigBytes);
    }

    quesail::ObjectStorageProfile prof;
    prof.provider = quesail::ObjectStorageProvider::MinIo;
    prof.endpoint = server.endpoint();
    prof.region = QStringLiteral("us-east-1");
    prof.accessKeyId = QStringLiteral("AK");
    prof.secretAccessKey = QStringLiteral("SK");
    prof.pathStyle = true;
    prof.useTls = false;

    quesail::ui::ObjectStorageTransferManager mgr;
    mgr.setMultipartThresholdBytes(64 * 1024);
    mgr.setMultipartPartSizeBytes(32 * 1024);
    QSignalSpy spy(&mgr, &quesail::ui::ObjectStorageTransferManager::transferFinished);

    mgr.enqueueUpload(prof, QStringLiteral("xfer"), QStringLiteral("small.txt"), smallPath);
    mgr.enqueueUpload(prof, QStringLiteral("xfer"), QStringLiteral("big.bin"), bigPath);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, 10000);

    QCOMPARE(server.objectData(QStringLiteral("xfer"), QStringLiteral("small.txt")), smallBytes);
    QCOMPARE(server.objectData(QStringLiteral("xfer"), QStringLiteral("big.bin")), bigBytes);
    QCOMPARE(server.lastMultipartParts, 3);

    const QString dlPath = tmp.filePath(QStringLiteral("downloaded.bin"));
    mgr.enqueueDownload(prof, QStringLiteral("xfer"), QStringLiteral("big.bin"), dlPath);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 3, 10000);

    QFile dl(dlPath);
    QVERIFY(dl.open(QIODevice::ReadOnly));
    QCOMPARE(dl.readAll(), bigBytes);
}

void ObjectStorageTest::paneUiListsObjectsAndPreviewsTextAndImage() {
    MockS3Server server;
    QVERIFY(server.start());
    server.seedObject(QStringLiteral("ui-bucket"), QStringLiteral("notes.json"),
                      QByteArrayLiteral("{\"hello\":\"quesail\"}"), QByteArrayLiteral("application/json"));

    QImage img(16, 16, QImage::Format_ARGB32);
    img.fill(Qt::blue);
    QByteArray pngBytes;
    QBuffer buf(&pngBytes);
    QVERIFY(buf.open(QIODevice::WriteOnly));
    QVERIFY(img.save(&buf, "PNG"));
    server.seedObject(QStringLiteral("ui-bucket"), QStringLiteral("logo.png"),
                      pngBytes, QByteArrayLiteral("image/png"));

    const auto profile = makeMockConnection(quesail::DatabaseKind::RustFs, server.endpoint());
    ObjectStoragePane pane(profile, QStringLiteral("ui-bucket"));
    pane.resize(1280, 760);
    pane.show();

    auto *grid = pane.findChild<QTreeView *>(QStringLiteral("objectStorageObjectGrid"));
    QVERIFY(grid != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(grid->model() && grid->model()->rowCount() == 2, 10000);

    auto *previewEdit = pane.findChild<QPlainTextEdit *>(QStringLiteral("objectStoragePreviewText"));
    QVERIFY(previewEdit != nullptr);

    int jsonRow = -1;
    int pngRow = -1;
    for (int r = 0; r < grid->model()->rowCount(); ++r) {
        const QString name = grid->model()->index(r, 0).data(Qt::DisplayRole).toString();
        if (name == QLatin1String("notes.json")) jsonRow = r;
        if (name == QLatin1String("logo.png")) pngRow = r;
    }
    QVERIFY(jsonRow >= 0 && pngRow >= 0);

    // Select JSON file and verify pretty preview
    grid->selectionModel()->select(grid->model()->index(jsonRow, 0),
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QTRY_VERIFY_WITH_TIMEOUT(previewEdit->toPlainText().contains(QStringLiteral("quesail")), 10000);

    // Select PNG file and verify inspector image preview loaded
    grid->selectionModel()->select(grid->model()->index(pngRow, 0),
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QTRY_VERIFY_WITH_TIMEOUT(pane.findChild<QLabel *>(QStringLiteral("objectStorageStatus"))
                                 ->text()
                                 .contains(QStringLiteral("图片")),
                             10000);
}

QTEST_MAIN(ObjectStorageTest)
#include "object_storage_test.moc"
