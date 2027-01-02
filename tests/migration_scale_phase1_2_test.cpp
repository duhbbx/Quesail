// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/migration_checkpoint_store.hpp"
#include "quesail/migration_chunk_verify.hpp"
#include "quesail/migration_load_guard.hpp"
#include "quesail/migration_pipeline.hpp"
#include "quesail/migration_scale.hpp"
#include "quesail/migration_sharding.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <atomic>
#include <thread>

using namespace quesail;

namespace {

ConnectionProfile makeSqliteProfile(const QString &dbPath) {
    QFile f(dbPath);
    if (!f.exists()) {
        if (f.open(QIODevice::WriteOnly))
            f.close();
    }
    ConnectionProfile p;
    p.id = QStringLiteral("sqlite-test-") + QFileInfo(dbPath).baseName();
    p.name = p.id;
    p.driver = DatabaseKind::SQLite;
    p.database = dbPath;
    return p;
}

TableDefinition makeItemsDef(const QString &tableName, bool withPk) {
    TableDefinition def;
    def.node.kind = QStringLiteral("table");
    def.node.object = def.node.name = tableName;
    def.node.schema = QStringLiteral("main");

    TableColumn c1;
    c1.name = QStringLiteral("id");
    c1.type = QStringLiteral("INTEGER");
    c1.primaryKey = withPk ? 1 : 0;
    c1.nullable = !withPk;
    def.columns.push_back(c1);

    TableColumn c2;
    c2.name = QStringLiteral("name");
    c2.type = QStringLiteral("TEXT");
    c2.nullable = true;
    def.columns.push_back(c2);

    TableColumn c3;
    c3.name = QStringLiteral("amount");
    c3.type = QStringLiteral("REAL");
    c3.nullable = true;
    def.columns.push_back(c3);
    return def;
}

void seedSqliteTable(Database &db, const QString &table, int count, bool withPk) {
    const QString ddl = withPk
                            ? QStringLiteral("CREATE TABLE %1 (id INTEGER PRIMARY KEY, name TEXT, amount REAL)").arg(table)
                            : QStringLiteral("CREATE TABLE %1 (id INTEGER, name TEXT, amount REAL)").arg(table);
    QVERIFY(db.execute(ddl, {}, cancellation()).error.isEmpty());
    QVERIFY(db.execute(QStringLiteral("BEGIN"), {}, cancellation()).error.isEmpty());
    for (int i = 1; i <= count; ++i) {
        const QString ins = QStringLiteral("INSERT INTO %1 (id, name, amount) VALUES (%2, 'item_%2', %3)")
                                .arg(table).arg(i).arg(double(i) * 1.5);
        QVERIFY(db.execute(ins, {}, cancellation()).error.isEmpty());
    }
    QVERIFY(db.execute(QStringLiteral("COMMIT"), {}, cancellation()).error.isEmpty());
}

} // namespace

class MigrationScalePhase12Test : public QObject {
    Q_OBJECT
private slots:
    void scaleOptionsJsonRoundTrip() {
        ScaleMigrationOptions opts;
        opts.availabilityMode = MigrationAvailabilityMode::OnlineCdcCutover;
        opts.executionTopology = MigrationExecutionTopology::DistributedCluster;
        opts.rowCountStrategy = MigrationRowCountStrategy::ExactCount;
        opts.writeTierPolicy = MigrationWriteTierPolicy::PreparedBatch;
        opts.verificationMode = MigrationVerificationMode::ChunkFingerprint;
        opts.chunkTargetRows = 250000;
        opts.maxConcurrentChunks = 16;
        opts.remoteCoordinatorUrl = QStringLiteral("https://master.internal/api/v1");
        opts.edgeZoneId = QStringLiteral("vpc-az1");
        opts.onlineCdc.watermarkColumn = QStringLiteral("updated_at");
        opts.onlineCdc.replayParallelism = 8;
        opts.objectStage.bucket = QStringLiteral("mig-bucket");

        const QJsonObject j = scaleMigrationOptionsToJson(opts);
        const ScaleMigrationOptions back = scaleMigrationOptionsFromJson(j);
        QCOMPARE(back.availabilityMode, MigrationAvailabilityMode::OnlineCdcCutover);
        QCOMPARE(back.executionTopology, MigrationExecutionTopology::DistributedCluster);
        QCOMPARE(back.rowCountStrategy, MigrationRowCountStrategy::ExactCount);
        QCOMPARE(back.writeTierPolicy, MigrationWriteTierPolicy::PreparedBatch);
        QCOMPARE(back.verificationMode, MigrationVerificationMode::ChunkFingerprint);
        QCOMPARE(back.chunkTargetRows, qint64(250000));
        QCOMPARE(back.maxConcurrentChunks, 16);
        QCOMPARE(back.remoteCoordinatorUrl, QStringLiteral("https://master.internal/api/v1"));
        QCOMPARE(back.edgeZoneId, QStringLiteral("vpc-az1"));
        QCOMPARE(back.onlineCdc.watermarkColumn, QStringLiteral("updated_at"));
        QCOMPARE(back.onlineCdc.replayParallelism, 8);
        QCOMPARE(back.objectStage.bucket, QStringLiteral("mig-bucket"));
    }

    void shardingPkAndKeylessRowidAndHalfSplit() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const ConnectionProfile p = makeSqliteProfile(dir.filePath(QStringLiteral("src.sqlite")));
        auto db = connectDatabase(p);
        seedSqliteTable(*db, QStringLiteral("orders"), 3500, true);
        seedSqliteTable(*db, QStringLiteral("events"), 2500, false);

        ScaleMigrationOptions opts;
        opts.chunkTargetRows = 1000;
        opts.maxConcurrentChunks = 4;

        MigrationObjectPlan pkObj;
        pkObj.objectKey = QStringLiteral("main.orders");
        pkObj.schema = QStringLiteral("main");
        pkObj.name = QStringLiteral("orders");
        const TableShardPlan pkPlan = planTableMigrationShards(*db, p, pkObj, makeItemsDef(QStringLiteral("orders"), true), opts);
        QCOMPARE(pkPlan.strategy, MigrationShardKind::PrimaryKeyRange);
        QVERIFY(pkPlan.shards.size() >= 3);

        const auto half = splitMigrationShardInHalf(pkPlan.shards.first(), DatabaseKind::SQLite);
        QVERIFY(half.has_value());
        QVERIFY(half->first.rangeLo == pkPlan.shards.first().rangeLo);
        QVERIFY(half->second.rangeHi == pkPlan.shards.first().rangeHi);

        MigrationObjectPlan keylessObj;
        keylessObj.objectKey = QStringLiteral("main.events");
        keylessObj.schema = QStringLiteral("main");
        keylessObj.name = QStringLiteral("events");
        const TableShardPlan klPlan = planTableMigrationShards(*db, p, keylessObj, makeItemsDef(QStringLiteral("events"), false), opts);
        QCOMPARE(klPlan.strategy, MigrationShardKind::PhysicalAddressRange);
        QVERIFY(klPlan.shards.size() >= 2);

        const EstimatedRowCount est = estimateTableRowCountFast(*db, p, pkObj.tablePlan.sourceTable.object.isEmpty() ? makeItemsDef(QStringLiteral("orders"), true).node : pkObj.tablePlan.sourceTable, {});
        QVERIFY(est.rows >= 2000);
    }

    void sqliteWalCheckpointStoreLifecycleAndSplit() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MigrationCheckpointStore store;
        QString err;
        QVERIFY2(store.open(dir.filePath(QStringLiteral("ckpt.sqlite")), &err), qPrintable(err));

        MigrationCheckpointTaskRow tr;
        tr.taskId = QStringLiteral("t1");
        tr.availabilityMode = QStringLiteral("offline_fast");
        tr.status = QStringLiteral("running");
        QVERIFY(store.upsertTask(tr));

        MigrationShard s0;
        s0.chunkId = QStringLiteral("c0");
        s0.tableKey = QStringLiteral("main.orders");
        s0.shardIndex = 0;
        s0.rangeLo = QStringLiteral("1");
        s0.rangeHi = QStringLiteral("1000");
        s0.predicateSql = QStringLiteral("id >= 1 AND id <= 1000");
        QVERIFY(store.saveShards(QStringLiteral("t1"), {s0}));

        const auto claimed = store.claimNextPendingChunk(QStringLiteral("t1"), QStringLiteral("w1"), 5000, 10000);
        QVERIFY(claimed.has_value());
        QCOMPARE(claimed->chunkId, QStringLiteral("c0"));

        QCOMPARE(store.reclaimExpiredLeases(QStringLiteral("t1"), 20000), 1);

        MigrationShard l = s0;
        l.chunkId = QStringLiteral("c0L");
        l.rangeHi = QStringLiteral("500");
        MigrationShard r = s0;
        r.chunkId = QStringLiteral("c0R");
        r.rangeLo = QStringLiteral("500");
        QVERIFY(store.splitChunkIntoTwo(QStringLiteral("t1"), QStringLiteral("c0"), l, r));

        const auto cLeft = store.claimNextPendingChunk(QStringLiteral("t1"), QStringLiteral("w2"), 5000, 21000);
        QVERIFY(cLeft.has_value());
        QCOMPARE(cLeft->chunkId, QStringLiteral("c0L"));
        QVERIFY(store.markChunkCompleted(QStringLiteral("t1"), QStringLiteral("c0L"), 500));
        QVERIFY(store.recordChunkDigests(QStringLiteral("t1"), QStringLiteral("c0L"), 500, 0xABCDULL, 500, 0xABCDULL));
    }

    void endToEndPipelineBulkIngestAndChunkVerifyBisect() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const ConnectionProfile srcP = makeSqliteProfile(dir.filePath(QStringLiteral("src2.sqlite")));
        const ConnectionProfile dstP = makeSqliteProfile(dir.filePath(QStringLiteral("dst2.sqlite")));
        auto srcDb = connectDatabase(srcP);
        auto dstDb = connectDatabase(dstP);

        seedSqliteTable(*srcDb, QStringLiteral("items"), 1200, true);
        QVERIFY(dstDb->execute(QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT, amount REAL)"), {}, cancellation()).error.isEmpty());

        QVERIFY(srcDb->hasTrait(DriverTraitId::StreamReader));
        QVERIFY(srcDb->hasTrait(DriverTraitId::ChunkDigest));
        QVERIFY(dstDb->hasTrait(DriverTraitId::BulkIngest));

        const TableDefinition def = makeItemsDef(QStringLiteral("items"), true);
        MigrationObjectPlan obj;
        obj.objectKey = QStringLiteral("main.items");
        obj.schema = QStringLiteral("main");
        obj.name = QStringLiteral("items");
        obj.targetName = QStringLiteral("items");
        obj.kind = MigrationObjectKind::Table;
        obj.tablePlan.sourceTable = def.node;
        obj.tablePlan.targetTable = def.node;
        obj.tablePlan.targetDefinition = def;

        MigrationTaskPlan plan;
        plan.dataConflict = DataConflictPolicy::TruncateAndInsert;
        MigrationExecutionOptions execOpts;
        execOpts.checkpointDir = dir.path();
        execOpts.scale.enableScalePipeline = true;
        execOpts.scale.chunkTargetRows = 400;
        execOpts.scale.maxConcurrentChunks = 2;

        ScaleTableTask st;
        st.slot = 0;
        st.tableKey = obj.objectKey;
        st.obj = &obj;
        st.targetDef = def;
        st.effectiveTargetName = QStringLiteral("items");
        st.transferCols = def.columns;
        st.srcQuotedCols = QStringList{QStringLiteral("\"id\""), QStringLiteral("\"name\""), QStringLiteral("\"amount\"")};
        st.dstQuotedCols = st.srcQuotedCols;
        st.pkColIndices = QVector<int>{0};
        st.srcPkQuoted = QStringList{QStringLiteral("\"id\"")};

        const ScaleStageResult sr = executeScaleTableDataStage(
            QStringLiteral("task-e2e"), srcP, dstP, QStringLiteral("main"),
            plan, execOpts, {st}, cancellation(), nullptr);
        QVERIFY2(sr.error.isEmpty(), qPrintable(sr.error));
        QCOMPARE(sr.totalMigratedRows, qint64(1200));
        QCOMPARE(sr.tierBySlot.value(0), MigrationWriteTierUsed::BulkIngest);

        // Verify matching fingerprint.
        MigrationShard fullShard;
        fullShard.chunkId = QStringLiteral("full");
        fullShard.tableKey = obj.objectKey;
        fullShard.kind = MigrationShardKind::PrimaryKeyRange;
        fullShard.splitColumn = QStringLiteral("id");
        fullShard.rangeLo = QStringLiteral("1");
        fullShard.rangeHi = QStringLiteral("1200");
        fullShard.loInclusive = true;
        fullShard.hiInclusive = true;
        fullShard.predicateSql = QStringLiteral("id >= 1 AND id <= 1200");

        const ChunkVerifyResult vrOk = verifyChunkFingerprint(
            *srcDb, srcP, def.node, *dstDb, dstP, def.node, fullShard,
            st.srcQuotedCols, st.dstQuotedCols);
        QVERIFY2(vrOk.error.isEmpty(), qPrintable(vrOk.error));
        QVERIFY(vrOk.matched);
        QVERIFY(vrOk.pushdownUsed);

        // Introduce 2 discrepancies and verify bisect + repair SQL.
        QVERIFY(dstDb->execute(QStringLiteral("UPDATE items SET name = 'corrupted' WHERE id = 300"), {}, cancellation()).error.isEmpty());
        QVERIFY(dstDb->execute(QStringLiteral("DELETE FROM items WHERE id = 950"), {}, cancellation()).error.isEmpty());

        const ChunkVerifyResult vrBad = verifyChunkFingerprint(
            *srcDb, srcP, def.node, *dstDb, dstP, def.node, fullShard,
            st.srcQuotedCols, st.dstQuotedCols);
        QVERIFY(!vrBad.matched);

        const QVector<ChunkDiffEntry> diffs = bisectMismatchedChunk(
            *srcDb, srcP, def.node, *dstDb, dstP, def.node, fullShard,
            st.srcQuotedCols, st.dstQuotedCols, {0}, 64, 12, 50);
        QCOMPARE(diffs.size(), 2);
        for (int i = 0; i < int(diffs.size()); ++i) {
            QVERIFY(!diffs.at(i).repairSql.isEmpty());
            QVERIFY2(dstDb->execute(diffs.at(i).repairSql, {}, cancellation()).error.isEmpty(),
                     qPrintable(diffs.at(i).repairSql));
        }

        const ChunkVerifyResult vrFixed = verifyChunkFingerprint(
            *srcDb, srcP, def.node, *dstDb, dstP, def.node, fullShard,
            st.srcQuotedCols, st.dstQuotedCols);
        QVERIFY(vrFixed.matched);
    }

    void sourceLoadGuardAimdBehavior() {
        SourceLoadGuardOptions opts;
        opts.maxSourceLagSeconds = 10;
        opts.maxQueryLatencyMs = 200;
        opts.adaptiveBackoff = true;
        opts.minConcurrentChunks = 1;

        SourceLoadGuard guard(opts, 8);
        QCOMPARE(guard.allowedConcurrency(), 8);

        SourceHealthSnapshot bad;
        bad.sampled = true;
        bad.replicaLagSeconds = 45;
        bad.observedQueryLatencyMs = 500;
        guard.recordSample(bad);
        QCOMPARE(guard.allowedConcurrency(), 4);
        QVERIFY(guard.isThrottled());
        QVERIFY(guard.recommendedBackoffMs() > 0);

        SourceHealthSnapshot good;
        good.sampled = true;
        good.replicaLagSeconds = 0;
        good.observedQueryLatencyMs = 10;
        for (int i = 0; i < 20; ++i)
            guard.recordSample(good);
        QCOMPARE(guard.allowedConcurrency(), 8);
        QCOMPARE(guard.recommendedBackoffMs(), 0);
    }
};

QTEST_MAIN(MigrationScalePhase12Test)
#include "migration_scale_phase1_2_test.moc"
