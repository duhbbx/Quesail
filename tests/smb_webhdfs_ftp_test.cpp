// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/remote_fs_browser_pane.hpp"
#include "quesail/object_storage.hpp"
#include "quesail/smb_client.hpp"
#include "quesail/webhdfs_ftp_extended.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QLabel>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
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

QByteArray buildMockSmb2NegotiateResponse(quint16 dialect) {
    QByteArray smb;
    // SMB2 Header (64 bytes)
    smb.append('\xFE');
    smb.append('S');
    smb.append('M');
    smb.append('B');
    smb.append(char(64));
    smb.append(char(0));
    smb.append(QByteArray(58, '\0'));
    // Minimal SMB2 NEGOTIATE Response body (8 bytes: StructureSize=65, SecurityMode=1, DialectRevision)
    smb.append(char(65));
    smb.append(char(0));
    smb.append(char(1));
    smb.append(char(0));
    smb.append(char(dialect & 0xFF));
    smb.append(char((dialect >> 8) & 0xFF));
    smb.append(char(0));
    smb.append(char(0));

    const int len = int(smb.size());
    QByteArray frame;
    frame.append('\x00');
    frame.append(char((len >> 16) & 0xFF));
    frame.append(char((len >> 8) & 0xFF));
    frame.append(char(len & 0xFF));
    frame.append(smb);
    return frame;
}

bool readHttpRequest(QTcpSocket &sock,
                     QByteArray *methodOut,
                     QByteArray *targetOut,
                     QByteArray *bodyOut,
                     int timeoutMs = 2000) {
    QByteArray buf;
    QElapsedTimer timer;
    timer.start();
    int headerEnd = -1;
    while (timer.elapsed() < timeoutMs) {
        headerEnd = buf.indexOf("\r\n\r\n");
        if (headerEnd >= 0)
            break;
        if (sock.bytesAvailable() <= 0 && !sock.waitForReadyRead(100))
            continue;
        buf += sock.readAll();
    }
    if (headerEnd < 0)
        return false;

    const QByteArray headerBlock = buf.left(headerEnd);
    QByteArray body = buf.mid(headerEnd + 4);
    const QList<QByteArray> lines = headerBlock.split('\n');
    if (lines.isEmpty())
        return false;
    const QList<QByteArray> reqLine = lines.at(0).trimmed().split(' ');
    if (int(reqLine.size()) < 2)
        return false;
    *methodOut = reqLine.at(0).trimmed().toUpper();
    *targetOut = reqLine.at(1).trimmed();

    int contentLength = 0;
    for (int i = 1; i < int(lines.size()); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        const int colon = line.indexOf(':');
        if (colon <= 0)
            continue;
        const QByteArray k = line.left(colon).trimmed().toLower();
        if (k == "content-length")
            contentLength = line.mid(colon + 1).trimmed().toInt();
    }

    while (int(body.size()) < contentLength && timer.elapsed() < timeoutMs) {
        if (sock.bytesAvailable() <= 0 && !sock.waitForReadyRead(100))
            continue;
        body += sock.readAll();
    }
    *bodyOut = body.left(contentLength);
    return true;
}

void writeHttpResponse(QTcpSocket &sock,
                       int status,
                       const QByteArray &reason,
                       const QByteArray &body = {},
                       const QByteArray &contentType = "application/json",
                       const QByteArray &location = {}) {
    QByteArray resp = "HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\n";
    if (!contentType.isEmpty())
        resp += "Content-Type: " + contentType + "\r\n";
    if (!location.isEmpty())
        resp += "Location: " + location + "\r\n";
    resp += "Content-Length: " + QByteArray::number(int(body.size())) + "\r\n";
    resp += "Connection: close\r\n\r\n";
    resp += body;
    sock.write(resp);
    sock.waitForBytesWritten(1000);
}

} // namespace

class SmbWebHdfsFtpTest final : public QObject {
    Q_OBJECT

private slots:
    void smbUrlAndPathSanitization() {
        const auto s1 = parseSmbUrl(QStringLiteral("smb://nas.local:1445/media/videos/2026"));
        QCOMPARE(s1.host, QStringLiteral("nas.local"));
        QCOMPARE(s1.port, 1445);
        QCOMPARE(s1.share, QStringLiteral("media"));
        QCOMPARE(s1.path, QStringLiteral("videos/2026"));

        const auto s2 = parseSmbUrl(QStringLiteral("//10.0.0.5/backup/db/../secrets"));
        QCOMPARE(s2.host, QStringLiteral("10.0.0.5"));
        QCOMPARE(s2.port, 445);
        QCOMPARE(s2.share, QStringLiteral("backup"));
        QVERIFY(!s2.path.contains(QStringLiteral("..")));
        QCOMPARE(s2.path, QStringLiteral("db/secrets"));

        const auto s3 = parseSmbUrl(QStringLiteral("smb://WORK\\alice:secretignored@[::1]:445/share/a"));
        QCOMPARE(s3.domain, QStringLiteral("WORK"));
        QCOMPARE(s3.username, QStringLiteral("alice"));
        QVERIFY(s3.password.isEmpty());
        QCOMPARE(s3.host, QStringLiteral("::1"));
        QCOMPARE(s3.port, 445);

        const QString dirty = QStringLiteral("\\..\\etc\r\n/./passwd/../shadow\\");
        const QString clean = sanitizeSmbPath(dirty);
        QCOMPARE(clean, QStringLiteral("etc/passwd/shadow"));
        QVERIFY(!clean.contains(QLatin1Char('\r')));
        QVERIFY(!clean.contains(QLatin1Char('\n')));

        ConnectionProfile p;
        p.driver = DatabaseKind::Smb;
        p.host = QStringLiteral("files.lan");
        p.port = 445;
        p.user = QStringLiteral("CORP\\bob");
        p.objectStorage.bucket = QStringLiteral("docs");
        p.database = QStringLiteral("reports/2026");
        const auto fromProf = smbConnectionSpecFromProfile(p);
        QCOMPARE(fromProf.host, QStringLiteral("files.lan"));
        QCOMPARE(fromProf.domain, QStringLiteral("CORP"));
        QCOMPARE(fromProf.username, QStringLiteral("bob"));
        QCOMPARE(fromProf.share, QStringLiteral("docs"));
        QCOMPARE(fromProf.path, QStringLiteral("reports/2026"));
    }

    void smb2PacketAndParsers() {
        const QByteArray pkt = buildSmb2NegotiatePacket();
        QVERIFY(int(pkt.size()) >= 4 + 64 + 36);
        QCOMPARE(pkt.at(0), char(0x00));
        QCOMPARE(pkt.at(4), char('\xFE'));
        QCOMPARE(pkt.at(5), char('S'));
        QCOMPARE(pkt.at(6), char('M'));
        QCOMPARE(pkt.at(7), char('B'));

        const QByteArray validResp = buildMockSmb2NegotiateResponse(0x0311);
        QVERIFY(validateSmb2NegotiateResponse(validResp));
        QVERIFY(!validateSmb2NegotiateResponse(QByteArray("SSH-2.0-OpenSSH_9.0\r\n")));
        QVERIFY(!validateSmb2NegotiateResponse(validResp.left(20)));
        QByteArray badMagic = validResp;
        badMagic[4] = 'X';
        QVERIFY(!validateSmb2NegotiateResponse(badMagic));

        const QString shareOutput = QStringLiteral(
            "\tSharename       Type      Comment\n"
            "\t---------       ----      -------\n"
            "\tmedia           Disk      Media Library\n"
            "\tteam docs       Disk      Shared Documents\n"
            "\tIPC$            IPC       IPC Service\n"
            "\tprinter         Printer   Office Printer\n"
            "\n"
            "SMB1 disabled -- no workgroup available\n");
        const auto shares = parseSmbclientShareList(shareOutput);
        QCOMPARE(int(shares.size()), 4);
        QCOMPARE(shares.at(0).name, QStringLiteral("media"));
        QCOMPARE(shares.at(0).type, QStringLiteral("Disk"));
        QCOMPARE(shares.at(1).name, QStringLiteral("team docs"));
        QCOMPARE(shares.at(2).type, QStringLiteral("IPC"));
        QCOMPARE(shares.at(3).type, QStringLiteral("Printer"));

        const QString dirOutput = QStringLiteral(
            "  .                                   D        0  Mon Jan  1 10:00:00 2024\n"
            "  ..                                  D        0  Mon Jan  1 10:00:00 2024\n"
            "  photos                              D        0  Tue Feb 13 14:22:05 2024\n"
            "  report 2026.pdf                     A   104857  Wed Mar  4 09:15:30 2026\n"
            "\n"
            "\t\t123456789 blocks of size 1024. 98765432 blocks available\n");
        const auto entries = parseSmbclientDirList(dirOutput, QStringLiteral("archive"));
        QCOMPARE(int(entries.size()), 2);
        QVERIFY(entries.at(0).isDirectory);
        QCOMPARE(entries.at(0).name, QStringLiteral("photos"));
        QCOMPARE(entries.at(0).fullPath, QStringLiteral("archive/photos"));
        QVERIFY(!entries.at(1).isDirectory);
        QCOMPARE(entries.at(1).name, QStringLiteral("report 2026.pdf"));
        QCOMPARE(entries.at(1).sizeBytes, qint64(104857));
    }

    void smbConnectionProbeMockServer() {
        // 1. Valid SMB2 Negotiate response
        {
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
                while (!done.load()) {
                    if (!server.waitForNewConnection(100))
                        continue;
                    QTcpSocket *s = server.nextPendingConnection();
                    if (!s)
                        continue;
                    if (s->waitForReadyRead(1000)) {
                        s->readAll();
                        s->write(buildMockSmb2NegotiateResponse(0x0311));
                        s->waitForBytesWritten(1000);
                    }
                    s->close();
                    delete s;
                }
            });
            ThreadJoinGuard guard{done, srv};
            const int port = portFuture.get();
            QVERIFY(port > 0);
            SmbConnectionSpec spec;
            spec.host = QStringLiteral("127.0.0.1");
            spec.port = port;
            QString info, err;
            const bool ok = testSmbConnection(spec, &info, &err, 3000);
            QVERIFY2(ok, qPrintable(err));
            QCOMPARE(info, QStringLiteral("SMB 3.1.1"));
        }

        // 2. Non-SMB TCP banner must be rejected
        {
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
                while (!done.load()) {
                    if (!server.waitForNewConnection(100))
                        continue;
                    QTcpSocket *s = server.nextPendingConnection();
                    if (!s)
                        continue;
                    s->write("SSH-2.0-FakeBanner\r\n");
                    s->waitForBytesWritten(500);
                    s->close();
                    delete s;
                }
            });
            ThreadJoinGuard guard{done, srv};
            const int port = portFuture.get();
            QVERIFY(port > 0);
            SmbConnectionSpec spec;
            spec.host = QStringLiteral("127.0.0.1");
            spec.port = port;
            QString info, err;
            QVERIFY(!testSmbConnection(spec, &info, &err, 3000));
            QVERIFY(!err.isEmpty());
        }
    }

    void webHdfsDetailedJsonAndMockOperations() {
        const QByteArray listJson =
            R"({"FileStatuses":{"FileStatus":[)"
            R"({"pathSuffix":"events.parquet","type":"FILE","length":2048,"permission":"640","owner":"hdfs","group":"supergroup","replication":3,"blockSize":134217728,"modificationTime":1700000000000},)"
            R"({"pathSuffix":"sub","type":"DIRECTORY","length":0,"permission":"755","owner":"hive","group":"hadoop","replication":0,"blockSize":0,"modificationTime":1700000001000})"
            R"(]}})";
        const auto parsed = parseWebHdfsDetailedStatusJson(listJson, QStringLiteral("/warehouse"));
        QCOMPARE(int(parsed.size()), 2);
        QCOMPARE(parsed.at(0).fullPath, QStringLiteral("/warehouse/events.parquet"));
        QCOMPARE(parsed.at(0).owner, QStringLiteral("hdfs"));
        QCOMPARE(parsed.at(0).group, QStringLiteral("supergroup"));
        QCOMPARE(parsed.at(0).replication, 3);
        QCOMPARE(parsed.at(0).blockSize, qint64(134217728));
        QVERIFY(parsed.at(1).isDirectory);

        const QByteArray singleJson =
            R"({"FileStatus":{"pathSuffix":"","type":"FILE","length":42,"permission":"644","owner":"alice","group":"users","replication":1,"blockSize":1024,"modificationTime":1700000002000}})";
        const auto single = parseWebHdfsDetailedStatusJson(singleJson, QStringLiteral("/tmp/a.txt"));
        QCOMPARE(int(single.size()), 1);
        QCOMPARE(single.at(0).fullPath, QStringLiteral("/tmp/a.txt"));
        QCOMPARE(single.at(0).length, qint64(42));

        // Mock WebHDFS NameNode + DataNode HTTP server
        std::atomic<bool> done{false};
        std::promise<int> portPromise;
        auto portFuture = portPromise.get_future();
        QByteArray storedPayload;
        std::atomic<bool> uploadHitDataNode{false};
        std::atomic<bool> downloadHitDataNode{false};
        int serverPort = 0;

        std::thread srv([&] {
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost, 0)) {
                portPromise.set_value(0);
                return;
            }
            serverPort = int(server.serverPort());
            portPromise.set_value(serverPort);
            while (!done.load()) {
                if (!server.waitForNewConnection(100))
                    continue;
                QTcpSocket *s = server.nextPendingConnection();
                if (!s)
                    continue;
                QByteArray method, target, body;
                if (readHttpRequest(*s, &method, &target, &body)) {
                    const QString t = QString::fromUtf8(target);
                    if (method == "GET" && t.contains(QStringLiteral("op=LISTSTATUS"))) {
                        writeHttpResponse(*s, 200, "OK", listJson);
                    } else if (method == "PUT" && t.contains(QStringLiteral("op=CREATE"))) {
                        const QByteArray loc = QStringLiteral("http://127.0.0.1:%1/datanode/upload").arg(serverPort).toUtf8();
                        writeHttpResponse(*s, 307, "Temporary Redirect", {}, "text/plain", loc);
                    } else if (method == "PUT" && t.startsWith(QStringLiteral("/datanode/upload"))) {
                        uploadHitDataNode.store(true);
                        storedPayload = body;
                        writeHttpResponse(*s, 201, "Created", {}, "application/octet-stream");
                    } else if (method == "GET" && t.contains(QStringLiteral("op=OPEN"))) {
                        const QByteArray loc = QStringLiteral("http://127.0.0.1:%1/datanode/download").arg(serverPort).toUtf8();
                        writeHttpResponse(*s, 307, "Temporary Redirect", {}, "text/plain", loc);
                    } else if (method == "GET" && t.startsWith(QStringLiteral("/datanode/download"))) {
                        downloadHitDataNode.store(true);
                        writeHttpResponse(*s, 200, "OK", storedPayload, "application/octet-stream");
                    } else if (method == "PUT" && t.contains(QStringLiteral("op=MKDIRS"))) {
                        writeHttpResponse(*s, 200, "OK", R"({"boolean":true})");
                    } else if (method == "PUT" && t.contains(QStringLiteral("op=RENAME"))) {
                        writeHttpResponse(*s, 200, "OK", R"({"boolean":true})");
                    } else if (method == "DELETE" && t.contains(QStringLiteral("op=DELETE"))) {
                        writeHttpResponse(*s, 200, "OK", R"({"boolean":true})");
                    } else if (method == "PUT" && t.contains(QStringLiteral("op=SETPERMISSION"))) {
                        writeHttpResponse(*s, 200, "OK", {});
                    } else {
                        writeHttpResponse(*s, 404, "Not Found", R"({"RemoteException":{"exception":"FileNotFoundException","message":"missing"}})");
                    }
                }
                s->close();
                delete s;
            }
        });
        ThreadJoinGuard guard{done, srv};
        const int port = portFuture.get();
        QVERIFY(port > 0);

        ObjectStorageProfile prof;
        prof.provider = ObjectStorageProvider::WebHdfs;
        prof.endpoint = QStringLiteral("127.0.0.1:%1").arg(port);
        prof.accessKeyId = QStringLiteral("hadoop");
        prof.useTls = false;

        QString err;
        const auto listed = listWebHdfsDirectory(prof, QStringLiteral("/warehouse"), &err, 3000);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(listed.size()), 2);

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString upFile = tmp.filePath(QStringLiteral("in.bin"));
        const QString downFile = tmp.filePath(QStringLiteral("out.bin"));
        const QByteArray payload("quesail-webhdfs-307-payload-data");
        {
            QFile f(upFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(payload);
        }

        const auto upRes = webHdfsUpload(prof, upFile, QStringLiteral("/warehouse/in.bin"), true, 3000);
        QVERIFY2(upRes.ok, qPrintable(upRes.error));
        QVERIFY(uploadHitDataNode.load());
        QCOMPARE(upRes.bytesTransferred, qint64(payload.size()));

        const auto dlRes = webHdfsDownload(prof, QStringLiteral("/warehouse/in.bin"), downFile, 1024 * 1024, 3000);
        QVERIFY2(dlRes.ok, qPrintable(dlRes.error));
        QVERIFY(downloadHitDataNode.load());
        {
            QFile f(downFile);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), payload);
        }

        QVERIFY(webHdfsMkdirs(prof, QStringLiteral("/warehouse/newdir"), 3000).ok);
        QVERIFY(webHdfsRename(prof, QStringLiteral("/warehouse/in.bin"), QStringLiteral("/warehouse/moved.bin"), 3000).ok);
        QVERIFY(webHdfsDelete(prof, QStringLiteral("/warehouse/moved.bin"), true, 3000).ok);
        QVERIFY(webHdfsSetPermission(prof, QStringLiteral("/warehouse/newdir"), QStringLiteral("755"), 3000).ok);
        QVERIFY(!webHdfsSetPermission(prof, QStringLiteral("/warehouse/newdir"), QStringLiteral("999"), 3000).ok);
    }

    void ftpEpsvAndMockTransferRoundTrip() {
        QCOMPARE(parseEpsvPort(QStringLiteral("229 Entering Extended Passive Mode (|||41234|)")), 41234);
        QCOMPARE(parseEpsvPort(QStringLiteral("229 Entering Extended Passive Mode (|||0|)")), -1);
        QCOMPARE(parseEpsvPort(QStringLiteral("229 Entering Extended Passive Mode (|||70000|)")), -1);
        QCOMPARE(parseEpsvPort(QStringLiteral("500 Unknown command")), -1);

        std::atomic<bool> done{false};
        std::promise<int> portPromise;
        auto portFuture = portPromise.get_future();
        QByteArray storedBytes;
        QString lastRenamedFrom;
        QString lastRenamedTo;

        std::thread srv([&] {
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost, 0)) {
                portPromise.set_value(0);
                return;
            }
            portPromise.set_value(int(server.serverPort()));
            while (!done.load()) {
                if (!server.waitForNewConnection(100))
                    continue;
                QTcpSocket *ctrl = server.nextPendingConnection();
                if (!ctrl)
                    continue;
                ctrl->write("220 MockFTPd Ready\r\n");
                ctrl->waitForBytesWritten(500);

                QTcpServer dataServer;
                QTcpSocket *dataSock = nullptr;
                QByteArray buf;
                while (!done.load() && ctrl->state() == QAbstractSocket::ConnectedState) {
                    if (ctrl->bytesAvailable() <= 0 && !ctrl->waitForReadyRead(100))
                        continue;
                    buf += ctrl->readAll();
                    while (true) {
                        const int nl = buf.indexOf('\n');
                        if (nl < 0)
                            break;
                        const QByteArray rawLine = buf.left(nl).trimmed();
                        buf.remove(0, nl + 1);
                        const QString line = QString::fromUtf8(rawLine);
                        const QString upper = line.toUpper();

                        if (upper.startsWith(QStringLiteral("USER "))) {
                            ctrl->write("331 Password required\r\n");
                        } else if (upper.startsWith(QStringLiteral("PASS "))) {
                            ctrl->write("230 Logged in\r\n");
                        } else if (upper.startsWith(QStringLiteral("TYPE "))) {
                            ctrl->write("200 Type set to I\r\n");
                        } else if (upper == QStringLiteral("EPSV")) {
                            dataServer.close();
                            if (dataServer.listen(QHostAddress::LocalHost, 0)) {
                                ctrl->write(QStringLiteral("229 Entering Extended Passive Mode (|||%1|)\r\n")
                                                .arg(dataServer.serverPort()).toUtf8());
                            } else {
                                ctrl->write("425 Can't open data connection\r\n");
                            }
                        } else if (upper.startsWith(QStringLiteral("STOR "))) {
                            if (!dataServer.hasPendingConnections())
                                dataServer.waitForNewConnection(1000);
                            dataSock = dataServer.nextPendingConnection();
                            if (!dataSock) {
                                ctrl->write("425 No data socket\r\n");
                            } else {
                                ctrl->write("150 Ok to send data\r\n");
                                ctrl->waitForBytesWritten(500);
                                QByteArray received;
                                QElapsedTimer t;
                                t.start();
                                while (t.elapsed() < 2000) {
                                    if (dataSock->bytesAvailable() > 0) {
                                        received += dataSock->readAll();
                                        continue;
                                    }
                                    if (dataSock->state() == QAbstractSocket::UnconnectedState)
                                        break;
                                    dataSock->waitForReadyRead(100);
                                }
                                received += dataSock->readAll();
                                storedBytes = received;
                                dataSock->close();
                                delete dataSock;
                                dataSock = nullptr;
                                dataServer.close();
                                ctrl->write("226 Transfer complete\r\n");
                            }
                        } else if (upper.startsWith(QStringLiteral("RETR "))) {
                            if (!dataServer.hasPendingConnections())
                                dataServer.waitForNewConnection(1000);
                            dataSock = dataServer.nextPendingConnection();
                            if (!dataSock) {
                                ctrl->write("425 No data socket\r\n");
                            } else {
                                ctrl->write("150 Opening binary data connection\r\n");
                                ctrl->waitForBytesWritten(500);
                                dataSock->write(storedBytes);
                                dataSock->waitForBytesWritten(1000);
                                dataSock->disconnectFromHost();
                                if (dataSock->state() != QAbstractSocket::UnconnectedState)
                                    dataSock->waitForDisconnected(500);
                                delete dataSock;
                                dataSock = nullptr;
                                dataServer.close();
                                ctrl->write("226 Transfer complete\r\n");
                            }
                        } else if (upper.startsWith(QStringLiteral("RNFR "))) {
                            lastRenamedFrom = line.mid(5).trimmed();
                            ctrl->write("350 Ready for destination name\r\n");
                        } else if (upper.startsWith(QStringLiteral("RNTO "))) {
                            lastRenamedTo = line.mid(5).trimmed();
                            ctrl->write("250 Rename successful\r\n");
                        } else if (upper == QStringLiteral("QUIT")) {
                            ctrl->write("221 Bye\r\n");
                            ctrl->waitForBytesWritten(500);
                            ctrl->close();
                            break;
                        } else {
                            ctrl->write("502 Command not implemented\r\n");
                        }
                        ctrl->waitForBytesWritten(500);
                    }
                }
                delete dataSock;
                dataServer.close();
                ctrl->close();
                delete ctrl;
            }
        });
        ThreadJoinGuard guard{done, srv};
        const int port = portFuture.get();
        QVERIFY(port > 0);

        ObjectStorageProfile prof;
        prof.provider = ObjectStorageProvider::Ftp;
        prof.endpoint = QStringLiteral("127.0.0.1:%1").arg(port);
        prof.accessKeyId = QStringLiteral("alice");
        prof.secretAccessKey = QStringLiteral("secret");
        prof.useTls = false;

        FtpTransferOptions opts;
        opts.explicitTls = false;
        opts.passiveMode = true;
        opts.timeoutMs = 3000;

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString upFile = tmp.filePath(QStringLiteral("upload.txt"));
        const QString dlFile = tmp.filePath(QStringLiteral("download.txt"));
        const QByteArray payload("quesail-ftp-epsv-binary-data-123456");
        {
            QFile f(upFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(payload);
        }

        const auto upRes = ftpUploadFile(prof, upFile, QStringLiteral("/upload.txt"), opts);
        QVERIFY2(upRes.ok, qPrintable(upRes.error));
        QCOMPARE(storedBytes, payload);
        QCOMPARE(upRes.bytesTransferred, qint64(payload.size()));

        const auto dlRes = ftpDownloadFile(prof, QStringLiteral("/upload.txt"), dlFile, opts, 1024 * 1024);
        QVERIFY2(dlRes.ok, qPrintable(dlRes.error));
        {
            QFile f(dlFile);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), payload);
        }

        const auto rnRes = ftpRenameEntry(prof, QStringLiteral("/upload.txt"), QStringLiteral("/renamed.txt"), opts);
        QVERIFY2(rnRes.ok, qPrintable(rnRes.error));
        QCOMPARE(lastRenamedFrom, QStringLiteral("/upload.txt"));
        QCOMPARE(lastRenamedTo, QStringLiteral("/renamed.txt"));
    }

    void remoteFsBrowserPaneSmokeTest() {
        for (const DatabaseKind kind : {DatabaseKind::Smb, DatabaseKind::WebHdfs, DatabaseKind::Ftp}) {
            ConnectionProfile prof;
            prof.driver = kind;
            prof.host.clear(); // Avoid spawning network threads in UI smoke test.
            prof.objectStorage.bucket = QStringLiteral("media");
            quesail::ui::RemoteFsBrowserPane pane(prof);
            auto *table = pane.findChild<QTableWidget *>();
            QVERIFY(table != nullptr);
            QCOMPARE(table->columnCount(), 6);
            auto *badge = pane.findChild<QLabel *>();
            QVERIFY(badge != nullptr);
        }
    }
};

QTEST_MAIN(SmbWebHdfsFtpTest)
#include "smb_webhdfs_ftp_test.moc"
