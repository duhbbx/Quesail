// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "object_storage_bookmarks.hpp"
#include "object_storage_inspector.hpp"
#include "object_storage_sync_dialog.hpp"
#include "object_storage_transfer.hpp"
#include "quesail/infra_connection.hpp"
#include "quesail/object_storage.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QMap>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QUrlQuery>
#include <QtTest/QtTest>
#include <cstring>

namespace {

void appendLe16(QByteArray &b, quint16 v) {
    b.append(char(v & 0xFF));
    b.append(char((v >> 8) & 0xFF));
}
void appendLe32(QByteArray &b, quint32 v) {
    b.append(char(v & 0xFF));
    b.append(char((v >> 8) & 0xFF));
    b.append(char((v >> 16) & 0xFF));
    b.append(char((v >> 24) & 0xFF));
}

QByteArray buildMinimalStoredZip(const QVector<QPair<QString, QByteArray>> &files) {
    QByteArray out;
    QByteArray cd;
    for (const auto &pair : files) {
        const QByteArray name = pair.first.toUtf8();
        const QByteArray data = pair.second;
        const quint32 localOffset = quint32(out.size());
        // Local file header
        appendLe32(out, 0x04034b50u);
        appendLe16(out, 20);
        appendLe16(out, 0);
        appendLe16(out, 0); // stored
        appendLe16(out, 0); appendLe16(out, 0);
        appendLe32(out, 0); // CRC
        appendLe32(out, quint32(data.size()));
        appendLe32(out, quint32(data.size()));
        appendLe16(out, quint16(name.size()));
        appendLe16(out, 0);
        out.append(name);
        out.append(data);

        // Central directory entry
        appendLe32(cd, 0x02014b50u);
        appendLe16(cd, 20); appendLe16(cd, 20);
        appendLe16(cd, 0); appendLe16(cd, 0);
        appendLe16(cd, 0); appendLe16(cd, 0);
        appendLe32(cd, 0);
        appendLe32(cd, quint32(data.size()));
        appendLe32(cd, quint32(data.size()));
        appendLe16(cd, quint16(name.size()));
        appendLe16(cd, 0); appendLe16(cd, 0);
        appendLe16(cd, 0); appendLe16(cd, 0);
        appendLe32(cd, 0);
        appendLe32(cd, localOffset);
        cd.append(name);
    }
    const quint32 cdOffset = quint32(out.size());
    const quint32 cdSize = quint32(cd.size());
    out.append(cd);
    // EOCD
    appendLe32(out, 0x06054b50u);
    appendLe16(out, 0); appendLe16(out, 0);
    appendLe16(out, quint16(files.size()));
    appendLe16(out, quint16(files.size()));
    appendLe32(out, cdSize);
    appendLe32(out, cdOffset);
    appendLe16(out, 0);
    return out;
}

class MockAdvancedServer final : public QObject {
    Q_OBJECT
public:
    explicit MockAdvancedServer(QObject *parent = nullptr) : QObject(parent) {
        server_ = new QTcpServer(this);
        connect(server_, &QTcpServer::newConnection, this, &MockAdvancedServer::accept);
    }

    bool start() { return server_->listen(QHostAddress::LocalHost, 0); }
    QString endpoint() const { return QStringLiteral("127.0.0.1:%1").arg(server_->serverPort()); }
    quint16 port() const { return server_->serverPort(); }

    void seedObject(const QString &key, const QByteArray &data) { objects_.insert(key, data); }
    QByteArray objectData(const QString &key) const { return objects_.value(key); }

    int rangeRequests = 0;
    int uploadPartsReceived = 0;
    int multipartAborts = 0;
    QString lastUploadId;
    QList<QByteArray> methodsSeen;

private:
    void accept() {
        while (auto *s = server_->nextPendingConnection()) {
            connect(s, &QTcpSocket::readyRead, this, [this, s] { read(s); });
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
        }
    }

    void read(QTcpSocket *s) {
        QByteArray &buf = bufs_[s];
        buf.append(s->readAll());
        const int end = buf.indexOf("\r\n\r\n");
        if (end < 0) return;
        const auto lines = buf.left(end).split('\n');
        const auto rl = lines.first().trimmed().split(' ');
        const QByteArray method = rl.at(0).trimmed().toUpper();
        const QByteArray target = rl.at(1).trimmed();
        QMap<QByteArray, QByteArray> hdrs;
        qint64 cl = 0;
        for (int i = 1; i < int(lines.size()); ++i) {
            const auto line = lines.at(i).trimmed();
            const int c = line.indexOf(':');
            if (c <= 0) continue;
            const auto k = line.left(c).trimmed().toLower();
            const auto v = line.mid(c + 1).trimmed();
            hdrs.insert(k, v);
            if (k == "content-length") cl = v.toLongLong();
        }
        if (buf.size() < end + 4 + cl) return;
        const QByteArray body = buf.mid(end + 4, int(cl));
        buf.remove(0, end + 4 + int(cl));

        const QUrl u(QStringLiteral("http://localhost") + QString::fromUtf8(target));
        const QString path = u.path();
        QMap<QString, QString> q;
        QUrlQuery uq(u);
        for (const auto &p : uq.queryItems(QUrl::FullyDecoded)) q.insert(p.first, p.second);
        methodsSeen.append(method);

        // WebDAV PROPFIND
        if (method == "PROPFIND") {
            const QByteArray xml =
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                "<d:multistatus xmlns:d=\"DAV:\">"
                "<d:response><d:href>" + path.toUtf8() + "</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response>"
                "<d:response><d:href>/dav/docs/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype><d:getlastmodified>2026-12-01</d:getlastmodified></d:prop></d:propstat></d:response>"
                "<d:response><d:href>/dav/readme.txt</d:href><d:propstat><d:prop><d:resourcetype/><d:getcontentlength>12</d:getcontentlength><d:getetag>\"abc\"</d:getetag></d:prop></d:propstat></d:response>"
                "</d:multistatus>";
            send(s, 207, "Multi-Status", xml, "application/xml");
            return;
        }

        // Multipart initiate
        if (method == "POST" && q.contains(QStringLiteral("uploads"))) {
            lastUploadId = QStringLiteral("adv-mp-1");
            send(s, 200, "OK", "<InitiateMultipartUploadResult><UploadId>adv-mp-1</UploadId></InitiateMultipartUploadResult>", "application/xml");
            return;
        }
        // Multipart part upload
        if (method == "PUT" && q.contains(QStringLiteral("uploadId")) && q.contains(QStringLiteral("partNumber"))) {
            ++uploadPartsReceived;
            const int pn = q.value(QStringLiteral("partNumber")).toInt();
            mpParts_[pn] = body;
            send(s, 200, "OK", {}, "application/xml", {{"ETag", "\"p-" + QByteArray::number(pn) + "\""}});
            return;
        }
        // Multipart complete
        if (method == "POST" && q.contains(QStringLiteral("uploadId"))) {
            QByteArray combined;
            for (auto it = mpParts_.cbegin(); it != mpParts_.cend(); ++it) combined.append(it.value());
            objects_.insert(path, combined);
            send(s, 200, "OK", "<CompleteMultipartUploadResult><ETag>\"done-4\"</ETag></CompleteMultipartUploadResult>", "application/xml");
            return;
        }
        if (method == "DELETE" && q.contains(QStringLiteral("uploadId"))) {
            ++multipartAborts;
            send(s, 204, "No Content", {}, "application/xml");
            return;
        }
        if (method == "PUT") {
            objects_.insert(path, body);
            const QByteArray md5 = QCryptographicHash::hash(body, QCryptographicHash::Md5).toHex();
            send(s, 200, "OK", {}, "application/xml", {{"ETag", "\"" + md5 + "\""}});
            return;
        }
        if (method == "HEAD") {
            if (!objects_.contains(path)) { send(s, 404, "Not Found", {}, "application/xml"); return; }
            send(s, 200, "OK", {}, "application/octet-stream",
                 {{"Content-Length", QByteArray::number(objects_.value(path).size())},
                  {"x-amz-restore", "ongoing-request=\"false\", expiry-date=\"Fri, 01 Jan 2027 00:00:00 GMT\""}});
            return;
        }
        if (method == "GET") {
            if (!objects_.contains(path)) { send(s, 404, "Not Found", {}, "application/xml"); return; }
            const QByteArray full = objects_.value(path);
            const QByteArray md5 = QCryptographicHash::hash(full, QCryptographicHash::Md5).toHex();
            if (hdrs.contains("range")) {
                ++rangeRequests;
                const QString r = QString::fromLatin1(hdrs.value("range")).mid(6);
                const auto parts = r.split('-');
                const qint64 start = parts.at(0).toLongLong();
                const qint64 endIdx = (parts.size() > 1 && !parts.at(1).isEmpty())
                    ? std::min<qint64>(full.size() - 1, parts.at(1).toLongLong())
                    : (full.size() - 1);
                const QByteArray slice = full.mid(int(start), int(endIdx - start + 1));
                send(s, 206, "Partial Content", slice, "application/octet-stream",
                     {{"Content-Range", QStringLiteral("bytes %1-%2/%3").arg(start).arg(endIdx).arg(full.size()).toLatin1()},
                      {"ETag", "\"" + md5 + "\""}});
                return;
            }
            send(s, 200, "OK", full, "application/octet-stream", {{"ETag", "\"" + md5 + "\""}});
            return;
        }
        send(s, 404, "Not Found", {}, "application/xml");
    }

    static void send(QTcpSocket *s, int code, const QByteArray &reason,
                     const QByteArray &body, const QByteArray &ct,
                     const QList<QPair<QByteArray, QByteArray>> &extra = {}) {
        QByteArray resp = "HTTP/1.1 " + QByteArray::number(code) + " " + reason + "\r\n";
        resp += "Content-Type: " + ct + "\r\n";
        resp += "Content-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n";
        for (const auto &h : extra) resp += h.first + ": " + h.second + "\r\n";
        resp += "\r\n" + body;
        s->write(resp);
        s->flush();
        s->disconnectFromHost();
    }

    QTcpServer *server_ = nullptr;
    QHash<QTcpSocket *, QByteArray> bufs_;
    QHash<QString, QByteArray> objects_;
    QMap<int, QByteArray> mpParts_;
};

} // namespace

class ObjectStorageAdvancedTest final : public QObject {
    Q_OBJECT

private slots:
    void lifecycleWebsiteAndRestoreXml();
    void remoteZipEocdAndCentralDirectory();
    void cloudImageProcessAndCdnPurge();
    void syncDiffPlannerPoliciesAndExcludes();
    void bookmarksAndLastPathPersist();
    void webDavConnectionCatalogAndTransfer();
    void parallelMultipartAndRangeResumeDownload();
    void inspectorRemoteZipPreview();
};

void ObjectStorageAdvancedTest::lifecycleWebsiteAndRestoreXml() {
    QVector<quesail::S3LifecycleRule> rules;
    quesail::S3LifecycleRule r;
    r.id = QStringLiteral("logs-tier");
    r.prefix = QStringLiteral("logs/");
    r.enabled = true;
    r.transitionDays = 30;
    r.transitionStorageClass = QStringLiteral("GLACIER");
    r.expirationDays = 180;
    r.abortIncompleteDays = 7;
    rules.append(r);

    QByteArray md5;
    const QByteArray xml = quesail::buildS3LifecycleXml(rules, &md5);
    QVERIFY(!md5.isEmpty());
    const auto parsed = quesail::parseS3LifecycleXml(xml);
    QCOMPARE(int(parsed.size()), 1);
    QCOMPARE(parsed.at(0).id, QStringLiteral("logs-tier"));
    QCOMPARE(parsed.at(0).transitionDays, 30);
    QCOMPARE(parsed.at(0).expirationDays, 180);
    QCOMPARE(parsed.at(0).abortIncompleteDays, 7);

    const QByteArray restoreXml = quesail::buildS3RestoreObjectXml(7, QStringLiteral("Expedited"));
    QVERIFY(restoreXml.contains("<Days>7</Days>"));
    QVERIFY(restoreXml.contains("Expedited"));
    QVERIFY(quesail::parseS3RestoreStatusHeader(QStringLiteral("ongoing-request=\"true\"")).contains(QStringLiteral("解冻中")));
    QVERIFY(quesail::parseS3RestoreStatusHeader(QStringLiteral("ongoing-request=\"false\", expiry-date=\"2027-01-01\"")).contains(QStringLiteral("2027-01-01")));

    quesail::S3WebsiteConfig wcfg{QStringLiteral("index.html"), QStringLiteral("404.html")};
    const auto parsedWeb = quesail::parseS3WebsiteXml(quesail::buildS3WebsiteXml(wcfg));
    QCOMPARE(parsedWeb.indexDocument, QStringLiteral("index.html"));
    QCOMPARE(parsedWeb.errorDocument, QStringLiteral("404.html"));
}

void ObjectStorageAdvancedTest::remoteZipEocdAndCentralDirectory() {
    const QByteArray zip = buildMinimalStoredZip({
        {QStringLiteral("docs/hello.txt"), QByteArrayLiteral("Hello Quesail ZIP!")},
        {QStringLiteral("data/items.json"), QByteArrayLiteral("[1,2,3]")}
    });
    qint64 cdOffset = 0;
    qint64 cdSize = 0;
    QVERIFY(quesail::parseZipEndOfCentralDirectory(zip, zip.size(), &cdOffset, &cdSize));
    const auto entries = quesail::parseZipCentralDirectory(zip.mid(int(cdOffset), int(cdSize)));
    QCOMPARE(int(entries.size()), 2);
    QCOMPARE(entries.at(0).name, QStringLiteral("docs/hello.txt"));
    QCOMPARE(entries.at(0).uncompressedSize, quint64(18));
    QCOMPARE(entries.at(1).name, QStringLiteral("data/items.json"));
}

void ObjectStorageAdvancedTest::cloudImageProcessAndCdnPurge() {
    quesail::ObjectStorageProfile oss;
    oss.provider = quesail::ObjectStorageProvider::AliyunOss;
    oss.customDomain = QStringLiteral("https://cdn.example.com");
    QVERIFY(quesail::buildImageProcessUrl(oss, QStringLiteral("b"), QStringLiteral("a.png"), 800, 80, QStringLiteral("webp"))
                .contains(QStringLiteral("x-oss-process=image/resize,w_800/quality,q_80/format,webp")));
    QVERIFY(quesail::buildCdnPurgeCommandHint(oss, {QStringLiteral("https://cdn.example.com/a.png")})
                .contains(QStringLiteral("aliyun cdn RefreshObjectCaches")));

    quesail::ObjectStorageProfile qiniu = oss;
    qiniu.provider = quesail::ObjectStorageProvider::QiniuKodo;
    QVERIFY(quesail::buildImageProcessUrl(qiniu, QStringLiteral("b"), QStringLiteral("a.png"), 640, 85, QStringLiteral("webp"))
                .contains(QStringLiteral("imageView2/2/w/640/q/85/format/webp")));
    QVERIFY(quesail::buildCdnPurgeCommandHint(qiniu, {QStringLiteral("https://cdn.example.com/a.png")})
                .contains(QStringLiteral("qshell cdnrefresh")));

    quesail::ObjectStorageProfile cos = oss;
    cos.provider = quesail::ObjectStorageProvider::TencentCos;
    QVERIFY(quesail::buildImageProcessUrl(cos, QStringLiteral("b"), QStringLiteral("a.png"), 500, 75, {})
                .contains(QStringLiteral("imageMogr2/thumbnail/500x/quality/75")));
}

void ObjectStorageAdvancedTest::syncDiffPlannerPoliciesAndExcludes() {
    using namespace quesail::ui;
    const QVector<SyncEntrySnapshot> src = {
        {QStringLiteral("same.txt"), 10, QStringLiteral("e1"), {}, {}},
        {QStringLiteral("changed.txt"), 20, QStringLiteral("e2"), {}, {}},
        {QStringLiteral("new.txt"), 5, QStringLiteral("e3"), {}, {}},
        {QStringLiteral("skip.tmp"), 5, QStringLiteral("e4"), {}, {}}
    };
    const QVector<SyncEntrySnapshot> dst = {
        {QStringLiteral("same.txt"), 10, QStringLiteral("e1"), {}, {}},
        {QStringLiteral("changed.txt"), 12, QStringLiteral("old"), {}, {}},
        {QStringLiteral("extra.log"), 99, QStringLiteral("e9"), {}, {}}
    };
    const auto inc = computeObjectSyncDiff(src, dst, SyncDirection::LocalToCloud, SyncPolicy::Incremental, {QStringLiteral("*.tmp")});
    QCOMPARE(int(inc.size()), 3);

    const auto mir = computeObjectSyncDiff(src, dst, SyncDirection::LocalToCloud, SyncPolicy::Mirror, {QStringLiteral("*.tmp")});
    QCOMPARE(int(mir.size()), 4);
    int deletes = 0;
    for (const auto &d : mir) if (d.action == SyncActionKind::Delete) ++deletes;
    QCOMPARE(deletes, 1);

    const auto addOnly = computeObjectSyncDiff(src, dst, SyncDirection::LocalToCloud, SyncPolicy::AddOnly, {QStringLiteral("*.tmp")});
    int uploads = 0;
    for (const auto &d : addOnly) if (d.action == SyncActionKind::Upload) ++uploads;
    QCOMPARE(uploads, 1);
}

void ObjectStorageAdvancedTest::bookmarksAndLastPathPersist() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    quesail::ui::ObjectStorageBookmarkStore store(tmp.path());
    store.addBookmark({QStringLiteral("p1"), QStringLiteral("assets"), QStringLiteral("images/"), QStringLiteral("图床")});
    const auto bms = store.bookmarks(QStringLiteral("p1"));
    QCOMPARE(int(bms.size()), 1);
    QCOMPARE(bms.at(0).label, QStringLiteral("图床"));
    store.saveLastPath(QStringLiteral("p1"), QStringLiteral("assets"), QStringLiteral("logs/2026/"));
    QString b, p;
    QVERIFY(store.loadLastPath(QStringLiteral("p1"), &b, &p));
    QCOMPARE(b, QStringLiteral("assets"));
    QCOMPARE(p, QStringLiteral("logs/2026/"));
    store.removeBookmark(QStringLiteral("p1"), QStringLiteral("assets"), QStringLiteral("images/"));
    QCOMPARE(int(store.bookmarks(QStringLiteral("p1")).size()), 0);
}

void ObjectStorageAdvancedTest::webDavConnectionCatalogAndTransfer() {
    MockAdvancedServer server;
    QVERIFY(server.start());

    quesail::ConnectionProfile cp;
    cp.id = QStringLiteral("dav-1");
    cp.name = QStringLiteral("Local DAV");
    cp.driver = quesail::DatabaseKind::WebDav;
    cp.host = QStringLiteral("127.0.0.1:%1/dav").arg(server.port());
    cp.tls = false;
    cp.user = QStringLiteral("admin");
    cp.password = QStringLiteral("pass");

    const auto out = quesail::testInfraConnection(cp);
    QVERIFY2(out.result.error.isEmpty(), qPrintable(out.result.error));
    QVERIFY(out.serverVersion.contains(QStringLiteral("WebDAV")));

    quesail::CatalogNode root;
    root.kind = QStringLiteral("connection");
    const auto cat = quesail::loadInfraCatalog(cp, root);
    QVERIFY2(cat.error.isEmpty(), qPrintable(cat.error));
    QCOMPARE(int(cat.nodes.size()), 1);
    QCOMPARE(cat.nodes.at(0).name, QStringLiteral("docs"));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString upFile = tmp.filePath(QStringLiteral("dav.txt"));
    { QFile f(upFile); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("webdav-bytes"); }

    quesail::ui::ObjectStorageTransferManager mgr;
    QSignalSpy spy(&mgr, &quesail::ui::ObjectStorageTransferManager::transferFinished);
    auto prof = quesail::objectStorageProfileFromConnection(cp);
    mgr.enqueueUpload(prof, QStringLiteral("docs"), QStringLiteral("dav.txt"), upFile);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 10000);
    QCOMPARE(server.objectData(QStringLiteral("/dav/docs/dav.txt")), QByteArrayLiteral("webdav-bytes"));
}

void ObjectStorageAdvancedTest::parallelMultipartAndRangeResumeDownload() {
    MockAdvancedServer server;
    QVERIFY(server.start());

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QByteArray big(128 * 1024, 'X');
    for (int i = 0; i < int(big.size()); ++i) big[i] = char('a' + (i % 26));
    const QString bigPath = tmp.filePath(QStringLiteral("big.bin"));
    { QFile f(bigPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(big); }

    quesail::ObjectStorageProfile prof;
    prof.provider = quesail::ObjectStorageProvider::MinIo;
    prof.endpoint = server.endpoint();
    prof.region = QStringLiteral("us-east-1");
    prof.accessKeyId = QStringLiteral("AK");
    prof.secretAccessKey = QStringLiteral("SK");
    prof.pathStyle = true;
    prof.useTls = false;

    quesail::ui::ObjectStorageTransferManager mgr;
    mgr.setPartConcurrency(4);
    mgr.setMultipartThresholdBytes(64 * 1024);
    mgr.setMultipartPartSizeBytes(32 * 1024);
    QSignalSpy spy(&mgr, &quesail::ui::ObjectStorageTransferManager::transferFinished);

    mgr.enqueueUpload(prof, QStringLiteral("b"), QStringLiteral("big.bin"), bigPath);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 10000);
    QCOMPARE(server.uploadPartsReceived, 4);
    QCOMPARE(server.objectData(QStringLiteral("/b/big.bin")), big);

    // Seed partial download (.quesail.part) with first 40 KiB and verify Range resume + ETag check
    const QString dlPath = tmp.filePath(QStringLiteral("resumed.bin"));
    {
        QFile part(dlPath + QStringLiteral(".quesail.part"));
        QVERIFY(part.open(QIODevice::WriteOnly));
        part.write(big.left(40 * 1024));
    }
    mgr.enqueueDownload(prof, QStringLiteral("b"), QStringLiteral("big.bin"), dlPath);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, 10000);
    QVERIFY(server.rangeRequests >= 1);
    QVERIFY(!QFile::exists(dlPath + QStringLiteral(".quesail.part")));
    QFile finalFile(dlPath);
    QVERIFY(finalFile.open(QIODevice::ReadOnly));
    QCOMPARE(finalFile.readAll(), big);
    QVERIFY(mgr.items().first().checksumVerified);
}

void ObjectStorageAdvancedTest::inspectorRemoteZipPreview() {
    MockAdvancedServer server;
    QVERIFY(server.start());
    const QByteArray zip = buildMinimalStoredZip({
        {QStringLiteral("report/summary.csv"), QByteArrayLiteral("a,b\n1,2\n")}
    });
    server.seedObject(QStringLiteral("/z/bundle.zip"), zip);

    quesail::ObjectStorageProfile prof;
    prof.provider = quesail::ObjectStorageProvider::MinIo;
    prof.endpoint = server.endpoint();
    prof.region = QStringLiteral("us-east-1");
    prof.accessKeyId = QStringLiteral("AK");
    prof.secretAccessKey = QStringLiteral("SK");
    prof.pathStyle = true;
    prof.useTls = false;

    quesail::ui::ObjectStorageInspector inspector;
    quesail::ObjectStorageEntry entry;
    entry.key = QStringLiteral("bundle.zip");
    entry.displayName = QStringLiteral("bundle.zip");
    entry.size = zip.size();
    inspector.inspectObject(prof, QStringLiteral("z"), entry);

    auto *zipTree = inspector.findChild<QTreeWidget *>(QStringLiteral("objectStorageZipTree"));
    QVERIFY(zipTree != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(zipTree->topLevelItemCount(), 1, 10000);
    QCOMPARE(zipTree->topLevelItem(0)->text(0), QStringLiteral("report/summary.csv"));
}

QTEST_MAIN(ObjectStorageAdvancedTest)
#include "object_storage_advanced_test.moc"
