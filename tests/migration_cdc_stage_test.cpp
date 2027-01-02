// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_cdc.hpp"
#include "quesail/migration_object_stage.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace quesail;

namespace {

ConnectionProfile makeSqliteProfile(const QString &dbPath) {
    QFile f(dbPath);
    if (!f.exists()) {
        if (f.open(QIODevice::WriteOnly))
            f.close();
    }
    ConnectionProfile p;
    p.id = QStringLiteral("cdc-test-") + QFileInfo(dbPath).baseName();
    p.name = p.id;
    p.driver = DatabaseKind::SQLite;
    p.database = dbPath;
    return p;
}

} // namespace

class MigrationCdcStageTest : public QObject {
    Q_OBJECT
private slots:
    void walSegmentedAppendReadAndCompact() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        CdcWalLog wal(dir.path(), 4096);
        QString err;
        QVERIFY2(wal.open(&err), qPrintable(err));

        for (int i = 1; i <= 50; ++i) {
            CdcRawEvent ev;
            ev.op = (i % 3 == 0) ? CdcOpKind::Update : CdcOpKind::Insert;
            ev.schema = QStringLiteral("main");
            ev.table = QStringLiteral("orders");
            ev.columns = QStringList{QStringLiteral("id"), QStringLiteral("note")};
            ev.pkColumns = QStringList{QStringLiteral("id")};
            ev.afterValues = QVariantList{i, QString(120, QLatin1Char('x'))};
            QVERIFY2(wal.append(ev, &err), qPrintable(err));
        }
        QCOMPARE(wal.lastSequence(), qint64(50));

        // Reopen WAL to verify recovery.
        CdcWalLog wal2(dir.path(), 4096);
        QVERIFY(wal2.open(&err));
        QCOMPARE(wal2.lastSequence(), qint64(50));

        int skipped = 0;
        const auto events = wal2.readFrom(25, 100, &skipped);
        QCOMPARE(skipped, 0);
        QCOMPARE(events.size(), 25);
        QCOMPARE(events.first().cursor.sequence, qint64(26));

        const int removed = wal2.compactBefore(45);
        QVERIFY(removed >= 1);
    }

    void watermarkCdcAndOrderedReplayEndToEnd() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const ConnectionProfile srcP = makeSqliteProfile(dir.filePath(QStringLiteral("src_cdc.sqlite")));
        const ConnectionProfile dstP = makeSqliteProfile(dir.filePath(QStringLiteral("dst_cdc.sqlite")));
        auto srcDb = connectDatabase(srcP);
        auto dstDb = connectDatabase(dstP);

        QVERIFY(srcDb->execute(QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, status TEXT, updated_at TEXT)"), {}, cancellation()).error.isEmpty());
        QVERIFY(dstDb->execute(QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, status TEXT, updated_at TEXT)"), {}, cancellation()).error.isEmpty());

        QVERIFY(srcDb->execute(QStringLiteral("INSERT INTO orders VALUES (1, 'new', '2027-01-01 00:00:01')"), {}, cancellation()).error.isEmpty());
        QVERIFY(srcDb->execute(QStringLiteral("INSERT INTO orders VALUES (2, 'paid', '2027-01-01 00:00:02')"), {}, cancellation()).error.isEmpty());
        QVERIFY(srcDb->execute(QStringLiteral("INSERT INTO orders VALUES (3, 'shipped', '2027-01-01 00:00:02')"), {}, cancellation()).error.isEmpty());

        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.object = node.name = QStringLiteral("orders");
        node.schema = QStringLiteral("main");

        WatermarkCdcSource wm(*srcDb, srcP, node,
                              QStringList{QStringLiteral("\"id\""), QStringLiteral("\"status\""), QStringLiteral("\"updated_at\"")},
                              QStringList{QStringLiteral("id"), QStringLiteral("status"), QStringLiteral("updated_at")},
                              QStringLiteral("updated_at"),
                              QStringList{QStringLiteral("id")});
        const CdcCapabilities caps = wm.probeCapabilities(cancellation());
        QVERIFY(caps.supported);
        QVERIFY(!caps.supportsDeletes);

        const CdcBatchResult batch1 = wm.readEvents({}, 10, cancellation());
        QVERIFY(batch1.error.isEmpty());
        QCOMPARE(batch1.events.size(), 3);

        const CdcReplayStats rs1 = CdcReplayEngine::replayBucket(*dstDb, dstP, QStringLiteral("main"), batch1.events);
        QVERIFY2(rs1.error.isEmpty(), qPrintable(rs1.error));
        QCOMPARE(rs1.eventsApplied, qint64(3));

        // Verify hash partitioning always puts same PK in same bucket.
        CdcRawEvent eUpd = batch1.events.first();
        eUpd.op = CdcOpKind::Update;
        CdcRawEvent eDel = batch1.events.first();
        eDel.op = CdcOpKind::Delete;
        QCOMPARE(CdcReplayEngine::partitionBucketForEvent(eUpd, 8),
                 CdcReplayEngine::partitionBucketForEvent(eDel, 8));

        // Apply delete & verify count == 2.
        const CdcReplayStats rsDel = CdcReplayEngine::replayBucket(*dstDb, dstP, QStringLiteral("main"), {eDel});
        QVERIFY2(rsDel.error.isEmpty(), qPrintable(rsDel.error));
        const QueryResult cnt = dstDb->execute(QStringLiteral("SELECT COUNT(*) FROM orders"), {1, 4096, 64}, cancellation());
        QCOMPARE(cnt.rows.front().front().toLongLong(), qint64(2));
    }

    void externalNdjsonAdapterAndCutoverController() {
        QByteArray json = R"({"op":"u","schema":"public","table":"users","pk":["id"],"ts_ms":1700000,"after":{"id":42,"name":"alice"},"before":{"id":42,"name":"bob"}})";
        CdcRawEvent ev;
        QString err;
        QVERIFY2(ExternalCdcAdapter::parseJsonLine(json, ev, &err), qPrintable(err));
        QCOMPARE(ev.op, CdcOpKind::Update);
        QCOMPARE(ev.table, QStringLiteral("users"));
        QCOMPARE(ev.pkColumns.first(), QStringLiteral("id"));

        MigrationCutoverController ctl(1500);
        QCOMPARE(ctl.state(), CutoverState::FullLoad);
        ctl.onFullLoadCompleted();
        QCOMPARE(ctl.state(), CutoverState::CatchingUp);
        ctl.updateLagMetrics(3000, 1200);
        QCOMPARE(ctl.state(), CutoverState::CatchingUp);
        ctl.updateLagMetrics(800, 500);
        QCOMPARE(ctl.state(), CutoverState::ReadyForCutover);
        QVERIFY(ctl.beginCutover(&err));
        ctl.advanceDrainCompleted();
        ctl.advanceSequencesCompleted(2);
        ctl.advanceVerified(true);
        QCOMPARE(ctl.state(), CutoverState::CutoverComplete);
    }

    void objectStageExportAndDialectLoadSql() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const ConnectionProfile srcP = makeSqliteProfile(dir.filePath(QStringLiteral("stage.sqlite")));
        auto srcDb = connectDatabase(srcP);
        QVERIFY(srcDb->execute(QStringLiteral("CREATE TABLE t (id INTEGER PRIMARY KEY, val TEXT)"), {}, cancellation()).error.isEmpty());
        QVERIFY(srcDb->execute(QStringLiteral("INSERT INTO t VALUES (1, 'hello, world'), (2, NULL)"), {}, cancellation()).error.isEmpty());

        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.object = node.name = QStringLiteral("t");
        node.schema = QStringLiteral("main");

        MigrationShard sh;
        sh.chunkId = QStringLiteral("t#s0");
        const StagedObjectFile f = writeShardStagingFile(
            *srcDb, srcP, node, sh,
            QStringList{QStringLiteral("\"id\""), QStringLiteral("\"val\"")},
            dir.path(), QStringLiteral("csv"));
        QCOMPARE(f.rowCount, qint64(2));
        QVERIFY(f.byteSize > 0);
        QVERIFY(QFile::exists(f.localPath));

        ObjectStorageStageOptions stageOpts;
        stageOpts.bucket = QStringLiteral("my-bucket");
        stageOpts.prefix = QStringLiteral("mig");
        stageOpts.format = QStringLiteral("parquet");
        const QString uri = buildObjectStageUri(stageOpts, QStringLiteral("job1"), QStringLiteral("t"), QStringLiteral("s0"));
        QCOMPARE(uri, QStringLiteral("s3://my-bucket/mig/job1/t/s0.parquet"));

        const auto chPlan = buildObjectStageLoadSql(DatabaseKind::ClickHouse, QStringLiteral("db.t"), {QStringLiteral("id"), QStringLiteral("val")}, uri, stageOpts);
        QVERIFY(chPlan.nativeSupported);
        QVERIFY(chPlan.loadSql.contains(QStringLiteral("s3(")));

        const auto dorisPlan = buildObjectStageLoadSql(DatabaseKind::Doris, QStringLiteral("db.t"), {QStringLiteral("id"), QStringLiteral("val")}, uri, stageOpts);
        QVERIFY(dorisPlan.nativeSupported);
        QVERIFY(dorisPlan.loadSql.contains(QStringLiteral("LOAD LABEL")));

        const auto pgPlan = buildObjectStageLoadSql(DatabaseKind::PostgreSQL, QStringLiteral("public.t"), {QStringLiteral("id"), QStringLiteral("val")}, uri, stageOpts);
        QVERIFY(pgPlan.nativeSupported);
        QVERIFY(pgPlan.loadSql.contains(QStringLiteral("COPY")));
    }

    void onlineReadinessAssessmentAndNativeCdcSpecs() {
        const NativeCdcQuerySpec pgSpec = buildNativeCdcQuerySpec(DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("orders"), {}, 100);
        QVERIFY(pgSpec.supported);
        const NativeCdcQuerySpec mySpec = buildNativeCdcQuerySpec(DatabaseKind::MySQL, QStringLiteral("db"), QStringLiteral("orders"), {}, 100);
        QVERIFY(mySpec.supported);
        const NativeCdcQuerySpec ssSpec = buildNativeCdcQuerySpec(DatabaseKind::SQLServer, QStringLiteral("dbo"), QStringLiteral("orders"), {}, 100);
        QVERIFY(ssSpec.supported);
        const NativeCdcQuerySpec orSpec = buildNativeCdcQuerySpec(DatabaseKind::Oracle, QStringLiteral("APP"), QStringLiteral("ORDERS"), {}, 100);
        QVERIFY(orSpec.supported);

        ConnectionProfile sqliteP;
        sqliteP.driver = DatabaseKind::SQLite;
        MigrationTaskPlan plan;
        ScaleMigrationOptions opts;
        opts.availabilityMode = MigrationAvailabilityMode::OnlineCdcCutover;
        opts.onlineCdc.cdcEngine = QStringLiteral("watermark");
        const auto items = assessScaleAndOnlineReadiness(nullptr, sqliteP, plan, opts);
        QVERIFY(!items.isEmpty());
    }
};

QTEST_MAIN(MigrationCdcStageTest)
#include "migration_cdc_stage_test.moc"
