// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/core/object_storage_extended.hpp"
#include "../src/drivers/data_files_catalog.hpp"
#include "../src/drivers/memcached.hpp"
#include "quesail/database_types.hpp"
#include "quesail/object_storage.hpp"

#include <QDir>
#include <QFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>
#include <atomic>
#include <future>
#include <thread>

using namespace quesail;

namespace {
struct ThreadJoinGuard {
    std::atomic<bool> &done;
    std::thread &thread;
    ~ThreadJoinGuard() {
        done.store(true);
        if (thread.joinable())
            thread.join();
    }
};
} // namespace

class Wave1StorageDataFilesMemcachedTest final : public QObject {
    Q_OBJECT

private slots:
    void databaseKindsRegistered() {
        const auto all = allDatabaseKinds();
        for (DatabaseKind k : {DatabaseKind::DataFiles, DatabaseKind::AzureBlob,
                               DatabaseKind::GoogleCloudStorage, DatabaseKind::WebHdfs,
                               DatabaseKind::Ftp, DatabaseKind::Memcached}) {
            QVERIFY(all.contains(k));
            QVERIFY(!databaseKindKey(k).isEmpty());
            QVERIFY(databaseKindKey(k) != QLatin1String("unknown"));
            QCOMPARE(databaseKindFromKey(databaseKindKey(k)), k);
            QVERIFY(!databaseKindName(k).isEmpty());
        }
        QVERIFY(isFileDatabase(DatabaseKind::DataFiles));
        QVERIFY(isObjectStorage(DatabaseKind::AzureBlob));
        QVERIFY(isObjectStorage(DatabaseKind::GoogleCloudStorage));
        QVERIFY(isObjectStorage(DatabaseKind::WebHdfs));
        QVERIFY(isObjectStorage(DatabaseKind::Ftp));
        QVERIFY(isCommandDatabase(DatabaseKind::Memcached));
    }

    void dataFilesScannerAndSqlBuilders() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        auto writeFile = [&](const QString &rel, const QByteArray &data) {
            const QString full = tmp.filePath(rel);
            QDir().mkpath(QFileInfo(full).absolutePath());
            QFile f(full);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(data);
        };
        writeFile(QStringLiteral("sales-2026.csv"), "id,amount\n1,100\n2,250\n");
        writeFile(QStringLiteral("nested/events.jsonl"), "{\"id\":1}\n{\"id\":2}\n");
        writeFile(QStringLiteral("notes.txt"), "ignored");

        const auto scanned = scanDataFileDatasets(tmp.path());
        QVERIFY(scanned.error.isEmpty());
        QCOMPARE(int(scanned.datasets.size()), 2);
        QCOMPARE(sanitizeDataFileViewName(QStringLiteral("2026 sales-data!")), QStringLiteral("t2026_sales_data"));
        QVERIFY(isQueryableObjectStorageFile(QStringLiteral("logs/a.parquet")));
        QVERIFY(!isQueryableObjectStorageFile(QStringLiteral("images/a.png")));

        const QString sql = buildDuckDbQueryForObjectPath(QStringLiteral("s3://my-bucket/events.csv"));
        QVERIFY(sql.contains(QStringLiteral("read_csv_auto('s3://my-bucket/events.csv')")));

        ConnectionProfile p;
        p.driver = DatabaseKind::DataFiles;
        p.database = tmp.path();
        auto db = connectDataFiles(p);
        QVERIFY(db != nullptr);
        QCOMPARE(int(db->tables().size()), 2);
        const auto qr = db->execute(QStringLiteral("SHOW TABLES"), {}, {});
        QVERIFY(qr.error.isEmpty());
        QCOMPARE(int(qr.rows.size()), 2);
    }

    void azureBlobSigningAndXmlParsing() {
        ObjectStorageProfile prof;
        prof.provider = ObjectStorageProvider::AzureBlob;
        prof.endpoint = QStringLiteral("acct.blob.core.windows.net");
        prof.accessKeyId = QStringLiteral("acct");
        prof.secretAccessKey = QString::fromLatin1(QByteArray("secret-key-bytes-123456").toBase64());
        prof.useTls = true;

        const QDateTime ts(QDate(2026, 1, 2), QTime(3, 4, 5), Qt::UTC);
        const auto req = signAzureBlobRequest(
            prof, "GET", QStringLiteral("data"), {},
            QMap<QString, QString>{{QStringLiteral("restype"), QStringLiteral("container")},
                                   {QStringLiteral("comp"), QStringLiteral("list")}},
            {}, {}, ts);
        QVERIFY(req.url.toString().startsWith(QStringLiteral("https://acct.blob.core.windows.net/data")));
        QVERIFY(req.headers.value("Authorization").startsWith("SharedKey acct:"));
        QCOMPARE(req.headers.value("x-ms-version"), QByteArray("2023-11-03"));

        // SAS mode skips SharedKey header and appends query params.
        prof.sessionToken = QStringLiteral("?sv=2023-11-03&sig=abc");
        const auto sasReq = signAzureBlobRequest(prof, "GET", QStringLiteral("data"), QStringLiteral("a.csv"));
        QVERIFY(!sasReq.headers.contains("Authorization"));
        QVERIFY(sasReq.url.query().contains(QStringLiteral("sig=abc")));

        const QByteArray containersXml =
            "<EnumerationResults><Containers>"
            "<Container><Name>logs</Name></Container>"
            "<Container><Name>warehouse</Name></Container>"
            "</Containers></EnumerationResults>";
        const auto containers = parseAzureContainersXml(containersXml);
        QCOMPARE(int(containers.size()), 2);
        QCOMPARE(containers.at(0).name, QStringLiteral("logs"));

        const QByteArray blobsXml =
            "<EnumerationResults><Blobs>"
            "<BlobPrefix><Name>raw/</Name></BlobPrefix>"
            "<Blob><Name>events.parquet</Name><Properties><Content-Length>4096</Content-Length><AccessTier>Hot</AccessTier></Properties></Blob>"
            "</Blobs></EnumerationResults>";
        const auto blobs = parseAzureBlobsXml(blobsXml);
        QCOMPARE(int(blobs.size()), 2);
        QVERIFY(blobs.at(0).folder);
        QCOMPARE(blobs.at(1).size, qint64(4096));
    }

    void webHdfsUrlAndJsonParsing() {
        ObjectStorageProfile prof;
        prof.provider = ObjectStorageProvider::WebHdfs;
        prof.endpoint = QStringLiteral("127.0.0.1:9870");
        prof.accessKeyId = QStringLiteral("hadoop");
        prof.useTls = false;

        const QUrl url = buildWebHdfsUrl(prof, QStringLiteral("/data/warehouse"), QStringLiteral("LISTSTATUS"));
        QCOMPARE(url.path(), QStringLiteral("/webhdfs/v1/data/warehouse"));
        QVERIFY(url.query().contains(QStringLiteral("op=LISTSTATUS")));
        QVERIFY(url.query().contains(QStringLiteral("user.name=hadoop")));

        const QByteArray json =
            R"({"FileStatuses":{"FileStatus":[)"
            R"({"pathSuffix":"part-0.parquet","type":"FILE","length":1024,"modificationTime":1700000000000,"permission":"644"},)"
            R"({"pathSuffix":"dt=2026","type":"DIRECTORY","length":0,"modificationTime":1700000001000,"permission":"755"})"
            R"(]}})";
        const auto entries = parseWebHdfsListStatusJson(json, QStringLiteral("/data"));
        QCOMPARE(int(entries.size()), 2);
        QCOMPARE(entries.at(0).key, QStringLiteral("/data/part-0.parquet"));
        QVERIFY(entries.at(1).folder);
    }

    void ftpParsersAndMockHandshake() {
        const QByteArray mlsd =
            "type=dir;modify=20260101010203; sub\r\n"
            "type=file;size=512;modify=20260102030405; data.csv\r\n";
        const auto me = parseFtpMlsdOutput(mlsd);
        QCOMPARE(int(me.size()), 2);
        QVERIFY(me.at(0).isDirectory);
        QCOMPARE(me.at(1).sizeBytes, qint64(512));

        const QByteArray unixList =
            "drwxr-xr-x 2 user grp 4096 Jan 01 10:00 logs\r\n"
            "-rw-r--r-- 1 user grp 2048 Jan 02 12:30 dump.sql\r\n";
        const auto le = parseFtpListOutput(unixList);
        QCOMPARE(int(le.size()), 2);
        QVERIFY(le.at(0).isDirectory);
        QCOMPARE(le.at(1).name, QStringLiteral("dump.sql"));

        // Mock FTP server on loopback thread (own QTcpServer inside the worker thread).
        std::atomic<bool> done{false};
        std::promise<int> portPromise;
        auto portFuture = portPromise.get_future();
        std::thread srv([&] {
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost, 0)) {
                portPromise.set_value(0);
                return;
            }
            portPromise.set_value(int(server.serverPort()));
            bool accepted = false;
            while (!done.load() && !accepted) {
                accepted = server.waitForNewConnection(100);
            }
            if (!accepted) return;
            QTcpSocket *s = server.nextPendingConnection();
            if (!s) return;
            s->write("220 MockFTP Ready\r\n");
            s->waitForBytesWritten(1000);
            while (!done.load() && s->state() == QAbstractSocket::ConnectedState) {
                if (!s->waitForReadyRead(100)) continue;
                const QByteArray cmd = s->readAll().trimmed().toUpper();
                if (cmd.startsWith("USER ")) s->write("331 Password required\r\n");
                else if (cmd.startsWith("PASS ")) s->write("230 Login successful\r\n");
                else if (cmd.startsWith("QUIT")) { s->write("221 Bye\r\n"); s->waitForBytesWritten(500); break; }
                s->waitForBytesWritten(500);
            }
            s->close();
            delete s;
        });
        ThreadJoinGuard joinGuard{done, srv};
        const int port = portFuture.get();
        QVERIFY(port > 0);
        ObjectStorageProfile ftpProf;
        ftpProf.provider = ObjectStorageProvider::Ftp;
        ftpProf.endpoint = QStringLiteral("127.0.0.1:%1").arg(port);
        ftpProf.accessKeyId = QStringLiteral("alice");
        ftpProf.secretAccessKey = QStringLiteral("secret");
        ftpProf.useTls = false;
        QString banner, err;
        const bool ok = testFtpConnection(ftpProf, &banner, &err, 3000);
        done.store(true);
        srv.join();
        QVERIFY2(ok, qPrintable(err));
        QVERIFY(banner.contains(QStringLiteral("MockFTP")));
    }

    void memcachedMockProtocolRoundTrip() {
        std::atomic<bool> done{false};
        std::promise<int> portPromise;
        auto portFuture = portPromise.get_future();
        QMap<QString, QByteArray> kv{{QStringLiteral("greeting"), "hello"}};
        std::thread srv([&] {
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost, 0)) {
                portPromise.set_value(0);
                return;
            }
            portPromise.set_value(int(server.serverPort()));
            bool accepted = false;
            while (!done.load() && !accepted) {
                accepted = server.waitForNewConnection(100);
            }
            if (!accepted) return;
            QTcpSocket *s = server.nextPendingConnection();
            if (!s) return;
            QByteArray buf;
            while (!done.load() && s->state() == QAbstractSocket::ConnectedState) {
                if (!s->waitForReadyRead(100)) continue;
                buf += s->readAll();
                while (true) {
                    const int nl = buf.indexOf('\n');
                    if (nl < 0) break;
                    QByteArray line = buf.left(nl).trimmed();
                    buf.remove(0, nl + 1);
                    if (line == "version") {
                        s->write("VERSION 1.6.28\r\n");
                    } else if (line == "stats") {
                        s->write("STAT curr_items 1\r\nSTAT uptime 42\r\nEND\r\n");
                    } else if (line == "lru_crawler metadump all") {
                        s->write("key=greeting exp=-1 la=1 cas=1 fetch=yes cls=1 size=5\r\nEND\r\n");
                    } else if (line.startsWith("get ")) {
                        const QString k = QString::fromUtf8(line.mid(4).trimmed());
                        if (kv.contains(k)) {
                            const QByteArray v = kv.value(k);
                            s->write("VALUE " + k.toUtf8() + " 0 " + QByteArray::number(v.size()) + "\r\n" + v + "\r\nEND\r\n");
                        } else {
                            s->write("END\r\n");
                        }
                    } else if (line.startsWith("set ")) {
                        const auto p = line.split(' ');
                        const QString k = QString::fromUtf8(p.at(1));
                        const int nbytes = p.at(4).toInt();
                        while (buf.size() < nbytes + 2) {
                            if (!s->waitForReadyRead(500)) break;
                            buf += s->readAll();
                        }
                        kv[k] = buf.left(nbytes);
                        buf.remove(0, nbytes + 2);
                        s->write("STORED\r\n");
                    } else if (line.startsWith("delete ")) {
                        const QString k = QString::fromUtf8(line.mid(7).trimmed());
                        s->write(kv.remove(k) > 0 ? "DELETED\r\n" : "NOT_FOUND\r\n");
                    } else if (line == "quit") {
                        s->close();
                        delete s;
                        return;
                    }
                    s->waitForBytesWritten(500);
                }
            }
            s->close();
            delete s;
        });
        ThreadJoinGuard joinGuard{done, srv};
        const int port = portFuture.get();
        QVERIFY(port > 0);

        ConnectionProfile p;
        p.driver = DatabaseKind::Memcached;
        p.host = QStringLiteral("127.0.0.1");
        p.port = port;
        p.tls = false;
        auto db = connectMemcached(p);
        QCOMPARE(db->serverVersion(), QStringLiteral("1.6.28"));

        const auto st = db->execute(QStringLiteral("STATS"), {}, {});
        QVERIFY(st.error.isEmpty());
        QCOMPARE(int(st.rows.size()), 2);

        const auto ks = db->execute(QStringLiteral("KEYS greet"), {}, {});
        QVERIFY(ks.error.isEmpty());
        QCOMPARE(int(ks.rows.size()), 1);
        QCOMPARE(ks.rows.at(0).at(0).toString(), QStringLiteral("greeting"));

        const auto g = db->execute(QStringLiteral("GET greeting"), {}, {});
        QVERIFY(g.error.isEmpty());
        QCOMPARE(g.rows.at(0).at(1).toString(), QStringLiteral("hello"));

        const auto sres = db->execute(QStringLiteral("SET foo bar"), {}, {});
        QVERIFY(sres.error.isEmpty());
        const auto g2 = db->execute(QStringLiteral("GET foo"), {}, {});
        QCOMPARE(g2.rows.at(0).at(1).toString(), QStringLiteral("bar"));

        const auto d = db->execute(QStringLiteral("DELETE foo"), {}, {});
        QCOMPARE(d.rows.at(0).at(0).toString(), QStringLiteral("DELETED"));

        done.store(true);
        db.reset();
        srv.join();
    }
};

QTEST_MAIN(Wave1StorageDataFilesMemcachedTest)
#include "wave1_storage_datafiles_memcached_test.moc"
