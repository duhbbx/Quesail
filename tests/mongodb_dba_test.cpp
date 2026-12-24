// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mongodb_tools_dialog.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/mongodb_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <limits>
#include <stdexcept>

using namespace quesail;

class MongoDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void commandBuildersAndKeyOrdering() {
        const QString profStatus = MongoDbaBuildProfilerStatusCommand();
        QCOMPARE(profStatus, QStringLiteral("{\"profile\":-1}"));
        QCOMPARE(parseDocumentCommand(profStatus).name, QStringLiteral("profile"));
        QVERIFY(parseDocumentCommand(profStatus).error.isEmpty());

        const QString setProf = MongoDbaBuildSetProfilerCommand(1, 250, 0.5);
        QVERIFY(setProf.startsWith(QStringLiteral("{\"profile\":1,")));
        QVERIFY(setProf.contains(QStringLiteral("\"slowms\":250")));
        QVERIFY(setProf.contains(QStringLiteral("\"sampleRate\":0.500")));
        QCOMPARE(parseDocumentCommand(setProf).name, QStringLiteral("profile"));
        QVERIFY(parseDocumentCommand(setProf).error.isEmpty());

        const QString slowOps = MongoDbaBuildSlowOpsCommand(999, 150);
        QVERIFY(slowOps.startsWith(QStringLiteral("{\"find\":\"system.profile\",")));
        QVERIFY(slowOps.contains(QStringLiteral("\"millis\":{\"$gte\":150}")));
        QVERIFY(slowOps.contains(QStringLiteral("\"limit\":500")));
        QCOMPARE(parseDocumentCommand(slowOps).name, QStringLiteral("find"));
        QVERIFY(parseDocumentCommand(slowOps).error.isEmpty());

        const QString curOp = MongoDbaBuildCurrentOpCommand(true, 10);
        QVERIFY(curOp.startsWith(QStringLiteral("{\"currentOp\":1,")));
        QVERIFY(curOp.contains(QStringLiteral("\"active\":true")));
        QVERIFY(curOp.contains(QStringLiteral("\"secs_running\":{\"$gte\":10}")));
        QCOMPARE(parseDocumentCommand(curOp).name, QStringLiteral("currentOp"));

        const QString killOp = MongoDbaBuildKillOpCommand(123456);
        QCOMPARE(killOp, QStringLiteral("{\"killOp\":1,\"op\":123456}"));
        QCOMPARE(parseDocumentCommand(killOp).name, QStringLiteral("killOp"));

        const QString rsCmd = MongoDbaBuildReplSetGetStatusCommand();
        QCOMPARE(rsCmd, QStringLiteral("{\"replSetGetStatus\":1}"));
        QCOMPARE(parseDocumentCommand(rsCmd).name, QStringLiteral("replSetGetStatus"));

        const QString oplogOld = MongoDbaBuildOplogBoundsCommand(true);
        QVERIFY(oplogOld.startsWith(QStringLiteral("{\"find\":\"oplog.rs\",")));
        QVERIFY(oplogOld.contains(QStringLiteral("\"$natural\":1")));
        QCOMPARE(parseDocumentCommand(oplogOld).name, QStringLiteral("find"));

        const QString oplogNew = MongoDbaBuildOplogBoundsCommand(false);
        QVERIFY(oplogNew.contains(QStringLiteral("\"$natural\":-1")));

        QCOMPARE(MongoDbaBuildListShardsCommand(), QStringLiteral("{\"listShards\":1}"));
        QCOMPARE(MongoDbaBuildBalancerStatusCommand(), QStringLiteral("{\"balancerStatus\":1}"));
        QCOMPARE(MongoDbaBuildBalancerStartCommand(30000),
                 QStringLiteral("{\"balancerStart\":1,\"maxTimeMS\":30000}"));
        QCOMPARE(MongoDbaBuildBalancerStopCommand(45000),
                 QStringLiteral("{\"balancerStop\":1,\"maxTimeMS\":45000}"));

        const QString chunksCmd = MongoDbaBuildChunkDistributionCommand(QStringLiteral("shop.orders"), 50);
        QVERIFY(chunksCmd.startsWith(QStringLiteral("{\"aggregate\":\"chunks\",")));
        QVERIFY(chunksCmd.contains(QStringLiteral("shop.orders")));
        QCOMPARE(parseDocumentCommand(chunksCmd).name, QStringLiteral("aggregate"));
        QVERIFY(parseDocumentCommand(chunksCmd).error.isEmpty());

        const QString idxCmd = MongoDbaBuildIndexStatsCommand(QStringLiteral("orders"));
        QVERIFY(idxCmd.startsWith(QStringLiteral("{\"aggregate\":\"orders\",")));
        QVERIFY(idxCmd.contains(QStringLiteral("$indexStats")));
        QCOMPARE(parseDocumentCommand(idxCmd).name, QStringLiteral("aggregate"));
        QVERIFY(parseDocumentCommand(idxCmd).error.isEmpty());

        const QString collCmd = MongoDbaBuildCollStatsCommand(QStringLiteral("orders"), 1024);
        QCOMPARE(collCmd, QStringLiteral("{\"collStats\":\"orders\",\"scale\":1024}"));
        QCOMPARE(parseDocumentCommand(collCmd).name, QStringLiteral("collStats"));
    }

    void validationRejectsInvalidInputs() {
        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateDatabaseName(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateDatabaseName(QStringLiteral("bad.db")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateDatabaseName(QStringLiteral("bad/db")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateDatabaseName(QString(65, QLatin1Char('a'))), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateCollectionName(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateCollectionName(QStringLiteral("bad$name")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateCollectionName(QStringLiteral(".hidden")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateCollectionName(QStringLiteral("a..b")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateHost(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaValidateHost(QStringLiteral("host;rm -rf /")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildSetProfilerCommand(-1, 100), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildSetProfilerCommand(3, 100), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildSetProfilerCommand(1, -5), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildSetProfilerCommand(1, 100, 1.5), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            MongoDbaBuildSetProfilerCommand(1, 100, std::numeric_limits<double>::quiet_NaN()),
            std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildSlowOpsCommand(10, -1), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildCurrentOpCommand(true, -2), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildKillOpCommand(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildKillOpCommand(-99), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(MongoDbaCalculateOplogWindow(-1, 100), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaCalculateOplogWindow(200, 100), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaCalculateOplogWindow(100, 200, -1, 100), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildBalancerStartCommand(100), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildBalancerStopCommand(9999999), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildCollStatsCommand(QStringLiteral("orders"), 0), std::runtime_error);

        MongoDbaBackupCliOptions badOpts;
        badOpts.host = QStringLiteral("127.0.0.1");
        badOpts.port = 27017;
        badOpts.targetPath = QString{};
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildDumpCliCommand(badOpts), std::runtime_error);

        badOpts.targetPath = QStringLiteral("./out");
        badOpts.port = 70000;
        QVERIFY_EXCEPTION_THROWN(MongoDbaBuildRestoreCliCommand(badOpts), std::runtime_error);
    }

    void jsonResultParsers() {
        // Profiler status
        QueryResult profRes;
        profRes.rows.append(QVector<QVariant>{
            QStringLiteral("{\"was\":1,\"slowms\":200,\"sampleRate\":0.25,\"ok\":1}")});
        const MongoDbaProfilerStatus ps = MongoDbaParseProfilerStatus(profRes);
        QVERIFY(ps.ok);
        QCOMPARE(ps.level, 1);
        QCOMPARE(ps.slowMs, 200);
        QCOMPARE(ps.sampleRate, 0.25);

        // Slow ops
        QueryResult slowRes;
        slowRes.rows.append(QVector<QVariant>{QStringLiteral(
            "{\"ts\":{\"$date\":\"2026-01-01T10:00:00.000Z\"},\"op\":\"query\",\"ns\":\"shop.orders\","
            "\"millis\":{\"$numberLong\":\"512\"},\"docsExamined\":10000,\"keysExamined\":0,"
            "\"nreturned\":25,\"planSummary\":\"COLLSCAN\",\"command\":{\"find\":\"orders\"}}")});
        const auto slowOps = MongoDbaParseSlowOps(slowRes);
        QCOMPARE(int(slowOps.size()), 1);
        QCOMPARE(slowOps.at(0).ns, QStringLiteral("shop.orders"));
        QCOMPARE(slowOps.at(0).millis, qint64(512));
        QCOMPARE(slowOps.at(0).planSummary, QStringLiteral("COLLSCAN"));

        // currentOp
        QueryResult opRes;
        opRes.rows.append(QVector<QVariant>{QStringLiteral(
            "{\"inprog\":[{\"opid\":8842,\"active\":true,\"secs_running\":14,\"op\":\"query\","
            "\"ns\":\"shop.items\",\"client\":\"10.0.0.5:51234\",\"waitingForLock\":true,"
            "\"command\":{\"find\":\"items\"}}],\"ok\":1}")});
        const auto ops = MongoDbaParseCurrentOps(opRes);
        QCOMPARE(int(ops.size()), 1);
        QCOMPARE(ops.at(0).opId, qint64(8842));
        QVERIFY(ops.at(0).active);
        QVERIFY(ops.at(0).waitingForLock);
        QCOMPARE(ops.at(0).secsRunning, qint64(14));

        // replSetGetStatus & lag
        QueryResult rsRes;
        rsRes.rows.append(QVector<QVariant>{QStringLiteral(
            "{\"set\":\"rs0\",\"ok\":1,\"members\":["
            "{\"_id\":0,\"name\":\"m1:27017\",\"health\":1,\"state\":1,\"stateStr\":\"PRIMARY\","
            "\"optimeDate\":{\"$date\":\"2026-01-01T12:00:30.000Z\"},\"pingMs\":0},"
            "{\"_id\":1,\"name\":\"m2:27017\",\"health\":1,\"state\":2,\"stateStr\":\"SECONDARY\","
            "\"optimeDate\":{\"$date\":\"2026-01-01T12:00:18.000Z\"},\"pingMs\":3.5,"
            "\"syncSourceHost\":\"m1:27017\"}]}")});
        const MongoDbaReplicaSetStatus rs = MongoDbaParseReplSetStatus(rsRes);
        QVERIFY(rs.ok);
        QCOMPARE(rs.setName, QStringLiteral("rs0"));
        QCOMPARE(rs.primaryName, QStringLiteral("m1:27017"));
        QCOMPARE(int(rs.members.size()), 2);
        QCOMPARE(rs.members.at(0).lagSeconds, 0.0);
        QCOMPARE(rs.members.at(1).lagSeconds, 12.0);
        QCOMPARE(rs.maxLagSeconds, 12.0);

        // Oplog window calculation & parsing
        QueryResult oldOpRes;
        oldOpRes.rows.append(QVector<QVariant>{
            QStringLiteral("{\"ts\":{\"$timestamp\":{\"t\":1700000000,\"i\":1}}}")});
        QueryResult newOpRes;
        newOpRes.rows.append(QVector<QVariant>{
            QStringLiteral("{\"ts\":{\"$timestamp\":{\"t\":1700086400,\"i\":1}}}")});
        QueryResult oplogStats;
        oplogStats.rows.append(QVector<QVariant>{
            QStringLiteral("{\"size\":536870912,\"maxSize\":1073741824,\"storageSize\":536870912}")});
        const MongoDbaOplogWindowInfo win =
            MongoDbaParseOplogWindowFromResults(oldOpRes, newOpRes, oplogStats);
        QVERIFY(win.valid);
        QCOMPARE(win.windowSeconds, qint64(86400));
        QCOMPARE(win.windowHours, 24.0);
        QCOMPARE(win.usedPercent, 50.0);
        QVERIFY(win.formattedWindow.contains(QStringLiteral("1d")));

        // listShards & balancerStatus
        QueryResult shardRes;
        shardRes.rows.append(QVector<QVariant>{QStringLiteral(
            "{\"shards\":[{\"_id\":\"shardA\",\"host\":\"rsA/a1:27018\",\"state\":1,\"draining\":false,\"tags\":[\"us-east\"]}],\"ok\":1}")});
        const auto shards = MongoDbaParseShards(shardRes);
        QCOMPARE(int(shards.size()), 1);
        QCOMPARE(shards.at(0).id, QStringLiteral("shardA"));
        QCOMPARE(shards.at(0).tags, QStringLiteral("us-east"));

        QueryResult balRes;
        balRes.rows.append(QVector<QVariant>{
            QStringLiteral("{\"mode\":\"full\",\"inBalancerRound\":true,\"numBalancerRounds\":42,\"ok\":1}")});
        const MongoDbaBalancerStatus bal = MongoDbaParseBalancerStatus(balRes);
        QVERIFY(bal.ok);
        QCOMPARE(bal.mode, QStringLiteral("full"));
        QVERIFY(bal.inBalancerRound);
        QCOMPARE(bal.numBalancerRounds, qint64(42));

        // Chunk distribution
        QueryResult chunkRes;
        chunkRes.rows.append(QVector<QVariant>{
            QStringLiteral("{\"_id\":{\"ns\":\"shop.orders\",\"shard\":\"shardA\"},\"chunks\":30}")});
        chunkRes.rows.append(QVector<QVariant>{
            QStringLiteral("{\"_id\":{\"ns\":\"shop.orders\",\"shard\":\"shardB\"},\"chunks\":10}")});
        const auto chunks = MongoDbaParseChunkDistribution(chunkRes);
        QCOMPARE(int(chunks.size()), 2);
        QCOMPARE(chunks.at(0).sharePercent, 75.0);
        QCOMPARE(chunks.at(1).sharePercent, 25.0);

        // $indexStats unused detection
        QueryResult idxRes;
        idxRes.rows.append(QVector<QVariant>{QStringLiteral(
            "{\"name\":\"_id_\",\"key\":{\"_id\":1},\"host\":\"m1:27017\",\"accesses\":{\"ops\":{\"$numberLong\":\"0\"}}}")});
        idxRes.rows.append(QVector<QVariant>{QStringLiteral(
            "{\"name\":\"unused_idx\",\"key\":{\"legacy\":1},\"host\":\"m1:27017\",\"accesses\":{\"ops\":{\"$numberLong\":\"0\"}}}")});
        idxRes.rows.append(QVector<QVariant>{QStringLiteral(
            "{\"name\":\"hot_idx\",\"key\":{\"userId\":1},\"host\":\"m1:27017\",\"accesses\":{\"ops\":{\"$numberLong\":\"500\"}}}")});
        const auto idxs = MongoDbaParseIndexStats(idxRes);
        QCOMPARE(int(idxs.size()), 3);
        QVERIFY(!idxs.at(0).isUnused);
        QVERIFY(idxs.at(1).isUnused);
        QVERIFY(!idxs.at(2).isUnused);
        QCOMPARE(idxs.at(2).accessesOps, qint64(500));

        // collStats
        QueryResult collRes;
        collRes.rows.append(QVector<QVariant>{QStringLiteral(
            "{\"ns\":\"shop.orders\",\"count\":1000,\"size\":409600,\"storageSize\":204800,"
            "\"totalIndexSize\":65536,\"nindexes\":3,\"avgObjSize\":409,\"capped\":false,\"ok\":1}")});
        const MongoDbaCollStatsInfo cs = MongoDbaParseCollStats(collRes);
        QVERIFY(cs.ok);
        QCOMPARE(cs.count, qint64(1000));
        QCOMPARE(cs.nIndexes, 3);
    }

    void redactedBackupAndRestoreCli() {
        MongoDbaBackupCliOptions opts;
        opts.host = QStringLiteral("mongo.internal");
        opts.port = 27017;
        opts.username = QStringLiteral("dba_user");
        opts.authDatabase = QStringLiteral("admin");
        opts.database = QStringLiteral("shop");
        opts.collection = QStringLiteral("orders");
        opts.targetPath = QStringLiteral("/backups/shop dir");
        opts.gzip = true;
        opts.oplog = true;
        opts.numParallelCollections = 8;

        const QString dumpCli = MongoDbaBuildDumpCliCommand(opts);
        QVERIFY(dumpCli.startsWith(QStringLiteral("mongodump ")));
        QVERIFY(dumpCli.contains(QStringLiteral("--password='<PASSWORD>'")));
        QVERIFY(dumpCli.contains(QStringLiteral("--gzip")));
        QVERIFY(dumpCli.contains(QStringLiteral("--oplog")));
        QVERIFY(dumpCli.contains(QStringLiteral("--numParallelCollections=8")));
        QVERIFY(dumpCli.contains(QStringLiteral("--out='/backups/shop dir'")));

        opts.dropBeforeRestore = true;
        opts.nsInclude = QStringLiteral("shop.*");
        const QString restoreCli = MongoDbaBuildRestoreCliCommand(opts);
        QVERIFY(restoreCli.startsWith(QStringLiteral("mongorestore ")));
        QVERIFY(restoreCli.contains(QStringLiteral("--password='<PASSWORD>'")));
        QVERIFY(restoreCli.contains(QStringLiteral("--gzip")));
        QVERIFY(restoreCli.contains(QStringLiteral("--oplogReplay")));
        QVERIFY(restoreCli.contains(QStringLiteral("--drop")));
        QVERIFY(restoreCli.contains(QStringLiteral("--numParallelCollections=8")));
        QVERIFY(restoreCli.contains(QStringLiteral("--nsInclude='shop.*'")));
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test Mongo");
        profile.driver = DatabaseKind::MongoDb;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 27017;
        profile.user = QStringLiteral("dba");
        profile.password = QStringLiteral("super-secret-value-never-shown");
        profile.database = QStringLiteral("shop");

        QPointer<ui::MongoDbToolsDialog> dlg(new ui::MongoDbToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("mongoDbaSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("mongoDbaPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("mongoDbaConsole"));
        auto *engineBadge = dlg->findChild<QLabel *>(QStringLiteral("mongoDbaEngineBadge"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(engineBadge != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(engineBadge->text(), QStringLiteral("MongoDB"));

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0 previews
        dlg->switchToPage(0);
        dlg->setProfilerFormValues(QStringLiteral("shop"), 1, 200, 0.5);
        dlg->setKillOpId(4242);
        auto *setProfBtn = dlg->findChild<QPushButton *>(QStringLiteral("mongoDbaPreviewSetProfilerBtn"));
        auto *killOpBtn = dlg->findChild<QPushButton *>(QStringLiteral("mongoDbaPreviewKillOpBtn"));
        QVERIFY(setProfBtn != nullptr);
        QVERIFY(killOpBtn != nullptr);
        setProfBtn->click();
        killOpBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("\"profile\":1")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("\"killOp\":1,\"op\":4242")));

        // Page 3 index stats & redacted CLI previews
        dlg->switchToPage(3);
        dlg->setIndexStatsCollection(QStringLiteral("shop"), QStringLiteral("orders"));
        dlg->setBackupFormValues(QStringLiteral("shop"), QStringLiteral("orders"),
                                 QStringLiteral("./bak"), true, true, 6);
        auto *idxBtn = dlg->findChild<QPushButton *>(QStringLiteral("mongoDbaPreviewIndexStatsBtn"));
        auto *dumpBtn = dlg->findChild<QPushButton *>(QStringLiteral("mongoDbaPreviewDumpCliBtn"));
        auto *restoreBtn = dlg->findChild<QPushButton *>(QStringLiteral("mongoDbaPreviewRestoreCliBtn"));
        QVERIFY(idxBtn != nullptr);
        QVERIFY(dumpBtn != nullptr);
        QVERIFY(restoreBtn != nullptr);
        idxBtn->click();
        dumpBtn->click();
        restoreBtn->click();

        const QString text = console->toPlainText();
        QVERIFY(text.contains(QStringLiteral("$indexStats")));
        QVERIFY(text.contains(QStringLiteral("mongodump")));
        QVERIFY(text.contains(QStringLiteral("mongorestore")));
        QVERIFY(text.contains(QStringLiteral("--password='<PASSWORD>'")));
        QVERIFY(!text.contains(profile.password));

        // 4-theme live refresh
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            ui::notifyThemeRefreshes();
            dlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dlg.isNull());
    }
};

QTEST_MAIN(MongoDbaTest)
#include "mongodb_dba_test.moc"
