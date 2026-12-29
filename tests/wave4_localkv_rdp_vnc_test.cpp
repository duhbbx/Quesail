// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/core/remote_desktop_tools.hpp"
#include "../src/drivers/local_kv.hpp"
#include "quesail/database_types.hpp"

#include <QDir>
#include <QFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <cstring>
#include <thread>

using namespace quesail;

namespace {
void writeLe32(QByteArray &buf, int off, quint32 v) {
    buf[off] = char(v & 0xFF);
    buf[off + 1] = char((v >> 8) & 0xFF);
    buf[off + 2] = char((v >> 16) & 0xFF);
    buf[off + 3] = char((v >> 24) & 0xFF);
}
void writeLe64(QByteArray &buf, int off, quint64 v) {
    writeLe32(buf, off, quint32(v & 0xFFFFFFFFULL));
    writeLe32(buf, off + 4, quint32(v >> 32));
}
} // namespace

class Wave4LocalKvRdpVncTest final : public QObject {
    Q_OBJECT

private slots:
    void kindsRegistered() {
        const auto all = allDatabaseKinds();
        for (DatabaseKind k : {DatabaseKind::RocksDb, DatabaseKind::LevelDb, DatabaseKind::BoltDb,
                               DatabaseKind::BadgerDb, DatabaseKind::Lmdb,
                               DatabaseKind::Rdp, DatabaseKind::Vnc}) {
            QVERIFY(all.contains(k));
            QVERIFY(!databaseKindKey(k).isEmpty());
            QCOMPARE(databaseKindFromKey(databaseKindKey(k)), k);
        }
        QVERIFY(isLocalKvDatabase(DatabaseKind::RocksDb));
        QVERIFY(isLocalKvDatabase(DatabaseKind::BoltDb));
        QVERIFY(isFileDatabase(DatabaseKind::Lmdb));
        QVERIFY(isCommandDatabase(DatabaseKind::LevelDb));
        QVERIFY(isRemoteDesktop(DatabaseKind::Rdp));
        QVERIFY(isRemoteDesktop(DatabaseKind::Vnc));
        QVERIFY(isNonDatabaseConnection(DatabaseKind::Rdp));
        QVERIFY(isNonDatabaseConnection(DatabaseKind::Vnc));
    }

    void lmdbAndBadgerInspection() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        // Minimal LMDB data.mdb meta header fixture.
        QByteArray lmdbBytes(128, char(0));
        writeLe32(lmdbBytes, 16, 0xBEEFC0DEu);
        writeLe32(lmdbBytes, 20, 1u);
        writeLe64(lmdbBytes, 32, 1048576ULL);
        writeLe64(lmdbBytes, 40, 2ULL);
        writeLe64(lmdbBytes, 48, 7ULL);
        const QString lmdbPath = tmp.filePath(QStringLiteral("data.mdb"));
        QFile f(lmdbPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(lmdbBytes);
        f.close();

        const auto meta = inspectLmdbMetaFile(lmdbPath);
        QVERIFY2(meta.valid, qPrintable(meta.error));
        QCOMPARE(meta.version, 1u);
        QCOMPARE(meta.txId, quint64(7));
        QCOMPARE(meta.mapSize, quint64(1048576));

        ConnectionProfile lp;
        lp.driver = DatabaseKind::Lmdb;
        lp.database = lmdbPath;
        auto ldb = connectLocalKv(lp);
        const auto qr = ldb->execute(QStringLiteral("STATS"), {}, {});
        QVERIFY(qr.error.isEmpty());
        QVERIFY(!qr.rows.isEmpty());

        // BadgerDB directory inventory fixture.
        const QString bdDir = tmp.filePath(QStringLiteral("badger"));
        QDir().mkpath(bdDir);
        QFile mf(bdDir + QStringLiteral("/MANIFEST")); QVERIFY(mf.open(QIODevice::WriteOnly)); mf.write("m"); mf.close();
        QFile sf(bdDir + QStringLiteral("/000001.sst")); QVERIFY(sf.open(QIODevice::WriteOnly)); sf.write("sstdata"); sf.close();
        const auto bd = inspectBadgerDirectory(bdDir);
        QVERIFY2(bd.valid, qPrintable(bd.error));
        QCOMPARE(bd.sstCount, 1);
        QVERIFY(bd.hasManifest);
    }

    void rdpFileAndLoopbackProbes() {
        RemoteDesktopSession sess;
        sess.host = QStringLiteral("win.internal");
        sess.port = 3390;
        sess.username = QStringLiteral("admin");
        sess.domain = QStringLiteral("CORP");
        const QString rdp = buildRdpFileContent(sess);
        QVERIFY(rdp.contains(QStringLiteral("full address:s:win.internal:3390")));
        QVERIFY(rdp.contains(QStringLiteral("username:s:CORP\\admin")));
        QVERIFY(rdp.contains(QStringLiteral("prompt for credentials:i:1")));
        QVERIFY(!rdp.contains(QStringLiteral("password"), Qt::CaseInsensitive));

        // VNC loopback RFB probe
        QTcpServer vncSrv;
        QVERIFY(vncSrv.listen(QHostAddress::LocalHost, 0));
        const int vncPort = vncSrv.serverPort();
        std::thread vt([&] {
            if (!vncSrv.waitForNewConnection(3000)) return;
            QTcpSocket *s = vncSrv.nextPendingConnection();
            s->write("RFB 003.008\n");
            s->waitForBytesWritten(1000);
            s->close();
        });
        QString banner, err;
        QVERIFY2(probeVncServer(QStringLiteral("127.0.0.1"), vncPort, &banner, &err, 3000), qPrintable(err));
        QCOMPARE(banner, QStringLiteral("RFB 003.008"));
        vt.join();

        // RDP loopback TPKT/X.224 Connection Confirm probe
        QTcpServer rdpSrv;
        QVERIFY(rdpSrv.listen(QHostAddress::LocalHost, 0));
        const int rdpPort = rdpSrv.serverPort();
        std::thread rt([&] {
            if (!rdpSrv.waitForNewConnection(3000)) return;
            QTcpSocket *s = rdpSrv.nextPendingConnection();
            s->waitForReadyRead(1000);
            s->readAll();
            static const unsigned char kConfirm[] = {0x03, 0x00, 0x00, 0x0B, 0x06, 0xD0, 0x00, 0x00, 0x12, 0x34, 0x00};
            s->write(reinterpret_cast<const char *>(kConfirm), sizeof(kConfirm));
            s->waitForBytesWritten(1000);
            s->close();
        });
        QString info;
        QVERIFY2(probeRdpServer(QStringLiteral("127.0.0.1"), rdpPort, &info, &err, 3000), qPrintable(err));
        QVERIFY(info.contains(QStringLiteral("X.224")));
        rt.join();
    }
};

QTEST_MAIN(Wave4LocalKvRdpVncTest)
#include "wave4_localkv_rdp_vnc_test.moc"
