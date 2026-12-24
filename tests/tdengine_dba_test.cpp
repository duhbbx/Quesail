// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tdengine_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "tdengine_tools_dialog.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class TdengineDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void identifierQuotingAndSqlBuilders() {
        QCOMPARE(quoteTdengineDbaIdentifier(QStringLiteral("power")), QStringLiteral("`power`"));
        QCOMPARE(quoteTdengineDbaIdentifier(QStringLiteral("my`db")), QStringLiteral("`my``db`"));
        QCOMPARE(quoteTdengineDbaLiteral(QStringLiteral("a'b\\c")), QStringLiteral("'a''b\\\\c'"));

        // Page 0: cluster nodes & vgroups
        QCOMPARE(buildTdengineDbaShowDnodesSql(), QStringLiteral("SHOW DNODES;"));
        QCOMPARE(buildTdengineDbaShowMnodesSql(), QStringLiteral("SHOW MNODES;"));
        QCOMPARE(buildTdengineDbaShowVgroupsSql(), QStringLiteral("SHOW VGROUPS;"));
        QCOMPARE(buildTdengineDbaShowVgroupsSql(QStringLiteral("power")),
                 QStringLiteral("SHOW `power`.VGROUPS;"));
        QCOMPARE(buildTdengineDbaShowQnodesSql(), QStringLiteral("SHOW QNODES;"));

        // Page 1: supertables, subtables & database stats
        QCOMPARE(buildTdengineDbaShowStablesSql(), QStringLiteral("SHOW STABLES;"));
        QCOMPARE(buildTdengineDbaShowStablesSql(QStringLiteral("iot`1")),
                 QStringLiteral("SHOW `iot``1`.STABLES;"));

        const QString insStables = buildTdengineDbaInsStablesSql(
            QStringLiteral("power"), QStringLiteral("meters%"), 999);
        QVERIFY(insStables.contains(QStringLiteral("INFORMATION_SCHEMA.INS_STABLES")));
        QVERIFY(insStables.contains(QStringLiteral("db_name = 'power'")));
        QVERIFY(insStables.contains(QStringLiteral("stable_name LIKE 'meters%'")));
        QVERIFY(insStables.contains(QStringLiteral("LIMIT 500;")));

        const QString insTables = buildTdengineDbaInsTablesSql(
            QStringLiteral("power"), QStringLiteral("meters"), QStringLiteral("d1%"), 0);
        QVERIFY(insTables.contains(QStringLiteral("INFORMATION_SCHEMA.INS_TABLES")));
        QVERIFY(insTables.contains(QStringLiteral("stable_name = 'meters'")));
        QVERIFY(insTables.contains(QStringLiteral("table_name LIKE 'd1%'")));
        QVERIFY(insTables.contains(QStringLiteral("LIMIT 1;")));

        const QString insDbs = buildTdengineDbaInsDatabasesSql(QStringLiteral("iot%"), 25);
        QVERIFY(insDbs.contains(QStringLiteral("INFORMATION_SCHEMA.INS_DATABASES")));
        QVERIFY(insDbs.contains(QStringLiteral("WHERE name LIKE 'iot%'")));
        QVERIFY(insDbs.contains(QStringLiteral("LIMIT 25;")));

        // Page 2: TTL, retention & compression
        QCOMPARE(buildTdengineDbaShowDatabasesSql(), QStringLiteral("SHOW DATABASES;"));
        TdengineDbaAlterDatabaseOptions alterOpts;
        alterOpts.database = QStringLiteral("power");
        alterOpts.keep = QStringLiteral("30d,90d,365d");
        alterOpts.duration = QStringLiteral("10D");
        alterOpts.comp = 2;
        alterOpts.buffer = 256;
        alterOpts.replica = 3;
        alterOpts.cacheModel = QStringLiteral("last_row");
        QCOMPARE(buildTdengineDbaAlterDatabaseSql(alterOpts),
                 QStringLiteral("ALTER DATABASE `power` KEEP 30d,90d,365d DURATION 10d COMP 2 BUFFER 256 REPLICA 3 CACHEMODEL 'last_row';"));
        QCOMPARE(buildTdengineDbaFlushDatabaseSql(QStringLiteral("power")),
                 QStringLiteral("FLUSH DATABASE `power`;"));

        // Page 3: queries, topics & streams
        QCOMPARE(buildTdengineDbaShowQueriesSql(), QStringLiteral("SHOW QUERIES;"));
        QCOMPARE(buildTdengineDbaKillQuerySql(QStringLiteral("12345:67")),
                 QStringLiteral("KILL QUERY '12345:67';"));
        QCOMPARE(buildTdengineDbaShowTopicsSql(), QStringLiteral("SHOW TOPICS;"));
        QCOMPARE(buildTdengineDbaShowStreamsSql(), QStringLiteral("SHOW STREAMS;"));
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteTdengineDbaIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTdengineDbaIdentifier(QStringLiteral("   ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTdengineDbaIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTdengineDbaIdentifier(QString(193, QLatin1Char('a'))), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTdengineDbaLiteral(QStringLiteral("bad\x01val")), std::runtime_error);

        QVERIFY(!validateTdengineDbaDurationSpec(QString{}, true));
        QVERIFY(!validateTdengineDbaDurationSpec(QStringLiteral("10d,20d"), false));
        QVERIFY(!validateTdengineDbaDurationSpec(QStringLiteral("1d,2d,3d,4d"), true));
        QVERIFY(!validateTdengineDbaDurationSpec(QStringLiteral("10x"), true));
        QVERIFY(validateTdengineDbaDurationSpec(QStringLiteral("365"), true));

        // ALTER DATABASE validation
        TdengineDbaAlterDatabaseOptions emptyOpts;
        emptyOpts.database = QStringLiteral("power");
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaAlterDatabaseSql(emptyOpts), std::runtime_error);

        TdengineDbaAlterDatabaseOptions badComp;
        badComp.database = QStringLiteral("power");
        badComp.comp = 3;
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaAlterDatabaseSql(badComp), std::runtime_error);

        TdengineDbaAlterDatabaseOptions badKeep;
        badKeep.database = QStringLiteral("power");
        badKeep.keep = QStringLiteral("365; DROP DATABASE power");
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaAlterDatabaseSql(badKeep), std::runtime_error);

        TdengineDbaAlterDatabaseOptions badDur;
        badDur.database = QStringLiteral("power");
        badDur.duration = QStringLiteral("10d,20d");
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaAlterDatabaseSql(badDur), std::runtime_error);

        TdengineDbaAlterDatabaseOptions badReplica;
        badReplica.database = QStringLiteral("power");
        badReplica.replica = 2;
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaAlterDatabaseSql(badReplica), std::runtime_error);

        TdengineDbaAlterDatabaseOptions badCache;
        badCache.database = QStringLiteral("power");
        badCache.cacheModel = QStringLiteral("invalid");
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaAlterDatabaseSql(badCache), std::runtime_error);

        // KILL QUERY validation
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaKillQuerySql(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaKillQuerySql(QStringLiteral("1:2'; DROP TABLE t;--")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaKillQuerySql(QStringLiteral("bad id")), std::runtime_error);

        // taosdump CLI validation
        TdengineDbaDumpCliOptions missingDb;
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaTaosdumpCli(missingDb), std::runtime_error);

        TdengineDbaDumpCliOptions badPort;
        badPort.database = QStringLiteral("power");
        badPort.port = 70000;
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaTaosdumpCli(badPort), std::runtime_error);

        TdengineDbaDumpCliOptions importNoDir;
        importNoDir.database = QStringLiteral("power");
        importNoDir.importMode = true;
        QVERIFY_EXCEPTION_THROWN(buildTdengineDbaTaosdumpCli(importNoDir), std::runtime_error);
    }

    void taosdumpCliAndRedactionPreservePortFlag() {
        TdengineDbaDumpCliOptions opts;
        opts.host = QStringLiteral("10.0.0.8");
        opts.port = 6030;
        opts.user = QStringLiteral("dba");
        opts.database = QStringLiteral("power");
        opts.tables = QStringList{QStringLiteral("meters"), QStringLiteral("d1")};
        opts.targetDir = QStringLiteral("/tmp/td dump");
        opts.schemaOnly = true;
        opts.threads = 8;
        opts.includePasswordPlaceholder = true;

        const QString cli = buildTdengineDbaTaosdumpCli(opts);
        QVERIFY(cli.contains(QStringLiteral("taosdump -h 10.0.0.8 -P 6030 -u dba -p'<PASSWORD>'")));
        QVERIFY(cli.contains(QStringLiteral("-o '/tmp/td dump'")));
        QVERIFY(cli.contains(QStringLiteral("-g -T 8 -D power meters d1")));

        // REST + all databases mode
        TdengineDbaDumpCliOptions restOpts;
        restOpts.host = QStringLiteral("10.0.0.9");
        restOpts.useRest = true;
        restOpts.restPort = 6041;
        restOpts.allDatabases = true;
        restOpts.includePasswordPlaceholder = true;
        const QString restCli = buildTdengineDbaTaosdumpCli(restOpts);
        QVERIFY(restCli.contains(QStringLiteral("-P 6041")));
        QVERIFY(restCli.contains(QStringLiteral("-R")));
        QVERIFY(restCli.contains(QStringLiteral("-A")));
        QVERIFY(restCli.contains(QStringLiteral("-p'<PASSWORD>'")));

        // Case-sensitive secret redaction preserves -P port and does not touch --port / my-program
        const QString raw = QStringLiteral("taosdump -h host -P 6030 -u root -p's3cr3t' --password=topsecret -D power");
        const QString redacted = redactTdengineDbaCliSecrets(raw);
        QVERIFY(redacted.contains(QStringLiteral("-P 6030")));
        QVERIFY(!redacted.contains(QStringLiteral("s3cr3t")));
        QVERIFY(!redacted.contains(QStringLiteral("topsecret")));
        QVERIFY(redacted.contains(QStringLiteral("-p'<PASSWORD>'")));
        QVERIFY(redacted.contains(QStringLiteral("--password='<PASSWORD>'")));

        const QString compact = QStringLiteral("taosdump -P6030 -psecret -D power");
        const QString redactedCompact = redactTdengineDbaCliSecrets(compact);
        QVERIFY(redactedCompact.contains(QStringLiteral("-P6030")));
        QVERIFY(!redactedCompact.contains(QStringLiteral("secret")));
        QVERIFY(redactedCompact.contains(QStringLiteral("-p'<PASSWORD>'")));
    }

    void queryResultParsers() {
        // Dnodes
        QueryResult dnodeRes;
        dnodeRes.columns = QStringList{
            QStringLiteral("id"), QStringLiteral("endpoint"), QStringLiteral("vnodes"),
            QStringLiteral("support_vnodes"), QStringLiteral("status"),
            QStringLiteral("create_time"), QStringLiteral("reboot_time"), QStringLiteral("note")};
        dnodeRes.rows.append(QVector<QVariant>{
            1, QStringLiteral("dnode1:6030"), 4, 32, QStringLiteral("ready"),
            QStringLiteral("2026-01-01"), QStringLiteral("2026-01-02"), QStringLiteral("primary")});
        const auto dnodes = parseTdengineDbaDnodes(dnodeRes);
        QCOMPARE(int(dnodes.size()), 1);
        QCOMPARE(dnodes.at(0).id, qint64(1));
        QCOMPARE(dnodes.at(0).endpoint, QStringLiteral("dnode1:6030"));
        QCOMPARE(dnodes.at(0).supportVnodes, qint64(32));

        // Mnodes
        QueryResult mnodeRes;
        mnodeRes.columns = QStringList{
            QStringLiteral("id"), QStringLiteral("endpoint"), QStringLiteral("role"),
            QStringLiteral("status"), QStringLiteral("create_time"),
            QStringLiteral("role_time"), QStringLiteral("note")};
        mnodeRes.rows.append(QVector<QVariant>{
            1, QStringLiteral("mnode1:6030"), QStringLiteral("leader"),
            QStringLiteral("ready"), QStringLiteral("2026-01-01"),
            QStringLiteral("2026-01-01"), QString{}});
        const auto mnodes = parseTdengineDbaMnodes(mnodeRes);
        QCOMPARE(int(mnodes.size()), 1);
        QCOMPARE(mnodes.at(0).role, QStringLiteral("leader"));

        // Vgroups
        QueryResult vgRes;
        vgRes.columns = QStringList{
            QStringLiteral("vgroup_id"), QStringLiteral("db_name"), QStringLiteral("tables"),
            QStringLiteral("v1_dnode"), QStringLiteral("v1_status"), QStringLiteral("cache_size")};
        vgRes.rows.append(QVector<QVariant>{
            2, QStringLiteral("power"), 120, 1, QStringLiteral("leader"), 16});
        const auto vgroups = parseTdengineDbaVgroups(vgRes);
        QCOMPARE(int(vgroups.size()), 1);
        QCOMPARE(vgroups.at(0).vgroupId, qint64(2));
        QCOMPARE(vgroups.at(0).tables, qint64(120));

        // Qnodes
        QueryResult qnodeRes;
        qnodeRes.columns = QStringList{
            QStringLiteral("id"), QStringLiteral("endpoint"), QStringLiteral("status")};
        qnodeRes.rows.append(QVector<QVariant>{3, QStringLiteral("qnode1:6030"), QStringLiteral("ready")});
        const auto qnodes = parseTdengineDbaQnodes(qnodeRes);
        QCOMPARE(int(qnodes.size()), 1);
        QCOMPARE(qnodes.at(0).id, qint64(3));

        // Stables
        QueryResult stRes;
        stRes.columns = QStringList{
            QStringLiteral("db_name"), QStringLiteral("stable_name"),
            QStringLiteral("columns"), QStringLiteral("tags"), QStringLiteral("tables")};
        stRes.rows.append(QVector<QVariant>{
            QStringLiteral("power"), QStringLiteral("meters"), 4, 2, 500});
        const auto stables = parseTdengineDbaStables(stRes);
        QCOMPARE(int(stables.size()), 1);
        QCOMPARE(stables.at(0).tables, qint64(500));

        // Subtables
        QueryResult subRes;
        subRes.columns = QStringList{
            QStringLiteral("db_name"), QStringLiteral("table_name"),
            QStringLiteral("stable_name"), QStringLiteral("type"),
            QStringLiteral("vgroup_id"), QStringLiteral("ttl")};
        subRes.rows.append(QVector<QVariant>{
            QStringLiteral("power"), QStringLiteral("d1001"),
            QStringLiteral("meters"), QStringLiteral("CHILD_TABLE"), 2, 30});
        const auto subtables = parseTdengineDbaTables(subRes);
        QCOMPARE(int(subtables.size()), 1);
        QCOMPARE(subtables.at(0).ttl, qint64(30));

        // Databases
        QueryResult dbRes;
        dbRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("ntables"), QStringLiteral("vgroups"),
            QStringLiteral("replica"), QStringLiteral("duration"), QStringLiteral("keep"),
            QStringLiteral("buffer"), QStringLiteral("comp"), QStringLiteral("status")};
        dbRes.rows.append(QVector<QVariant>{
            QStringLiteral("power"), 500, 2, 3, QStringLiteral("10d"),
            QStringLiteral("365d"), 256, 2, QStringLiteral("ready")});
        const auto dbs = parseTdengineDbaDatabases(dbRes);
        QCOMPARE(int(dbs.size()), 1);
        QCOMPARE(dbs.at(0).comp, qint64(2));
        QCOMPARE(dbs.at(0).keep, QStringLiteral("365d"));

        // Queries
        QueryResult qRes;
        qRes.columns = QStringList{
            QStringLiteral("qid"), QStringLiteral("client"), QStringLiteral("user"),
            QStringLiteral("sql"), QStringLiteral("time_cost"), QStringLiteral("status"),
            QStringLiteral("node_id")};
        qRes.rows.append(QVector<QVariant>{
            QStringLiteral("12345:6"), QStringLiteral("10.0.0.2:41200"), QStringLiteral("root"),
            QStringLiteral("SELECT * FROM meters"), QStringLiteral("1.25s"),
            QStringLiteral("running"), 1});
        const auto queries = parseTdengineDbaQueries(qRes);
        QCOMPARE(int(queries.size()), 1);
        QCOMPARE(queries.at(0).queryId, QStringLiteral("12345:6"));

        // Topics
        QueryResult tRes;
        tRes.columns = QStringList{
            QStringLiteral("topic_name"), QStringLiteral("db_name"),
            QStringLiteral("sql"), QStringLiteral("vgroups")};
        tRes.rows.append(QVector<QVariant>{
            QStringLiteral("t_meters"), QStringLiteral("power"),
            QStringLiteral("SELECT * FROM meters"), 2});
        const auto topics = parseTdengineDbaTopics(tRes);
        QCOMPARE(int(topics.size()), 1);
        QCOMPARE(topics.at(0).topicName, QStringLiteral("t_meters"));

        // Streams
        QueryResult sRes;
        sRes.columns = QStringList{
            QStringLiteral("stream_name"), QStringLiteral("db_name"),
            QStringLiteral("target_db"), QStringLiteral("target_table"),
            QStringLiteral("status"), QStringLiteral("sql")};
        sRes.rows.append(QVector<QVariant>{
            QStringLiteral("s_avg"), QStringLiteral("power"),
            QStringLiteral("power"), QStringLiteral("avg_meters"),
            QStringLiteral("running"), QStringLiteral("SELECT avg(current) FROM meters")});
        const auto streams = parseTdengineDbaStreams(sRes);
        QCOMPARE(int(streams.size()), 1);
        QCOMPARE(streams.at(0).streamName, QStringLiteral("s_avg"));
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test TDengine");
        profile.driver = DatabaseKind::Tdengine;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 6030;
        profile.user = QStringLiteral("root");
        profile.database = QStringLiteral("power");

        QPointer<ui::TdengineToolsDialog> dlg(new ui::TdengineToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("tdengineSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("tdenginePages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("tdengineConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0 preview button
        dlg->switchToPage(0);
        auto *previewDnodesBtn = dlg->findChild<QPushButton *>(QStringLiteral("tdenginePreviewDnodesBtn"));
        QVERIFY(previewDnodesBtn != nullptr);
        previewDnodesBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("SHOW DNODES;")));

        // Page 2 ALTER DATABASE & FLUSH DATABASE preview buttons
        dlg->switchToPage(2);
        dlg->setAlterDatabaseFormValues(QStringLiteral("power"), QStringLiteral("365d"), QStringLiteral("10d"), 2);
        auto *previewAlterBtn = dlg->findChild<QPushButton *>(QStringLiteral("tdenginePreviewAlterDbBtn"));
        auto *previewFlushBtn = dlg->findChild<QPushButton *>(QStringLiteral("tdenginePreviewFlushDbBtn"));
        QVERIFY(previewAlterBtn != nullptr);
        QVERIFY(previewFlushBtn != nullptr);
        previewAlterBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("ALTER DATABASE `power` KEEP 365d DURATION 10d COMP 2;")));
        previewFlushBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("FLUSH DATABASE `power`;")));

        // Page 3 KILL QUERY & taosdump CLI preview buttons
        dlg->switchToPage(3);
        dlg->setKillQueryId(QStringLiteral("98765:4"));
        auto *previewKillBtn = dlg->findChild<QPushButton *>(QStringLiteral("tdenginePreviewKillQueryBtn"));
        QVERIFY(previewKillBtn != nullptr);
        previewKillBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("KILL QUERY '98765:4';")));

        dlg->setTaosdumpFormValues(QStringLiteral("power"), QStringLiteral("/tmp/dump"), false, true, false, false);
        auto *previewDumpBtn = dlg->findChild<QPushButton *>(QStringLiteral("tdenginePreviewTaosdumpBtn"));
        QVERIFY(previewDumpBtn != nullptr);
        previewDumpBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("taosdump -h 127.0.0.1 -P 6030 -u root -p'<PASSWORD>'")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("-D power")));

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

QTEST_MAIN(TdengineDbaTest)
#include "tdengine_dba_test.moc"
