// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/timeseries_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"
#include "timeseries_tools_dialog.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class TimeSeriesDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineMetadataAndEndpoints() {
        QVERIFY(TimeSeriesDbaIsSupportedKind(DatabaseKind::IoTDb));
        QVERIFY(TimeSeriesDbaIsSupportedKind(DatabaseKind::InfluxDb));
        QVERIFY(TimeSeriesDbaIsSupportedKind(DatabaseKind::InfluxDb3));
        QVERIFY(TimeSeriesDbaIsSupportedKind(DatabaseKind::QuestDb));
        QVERIFY(TimeSeriesDbaIsSupportedKind(DatabaseKind::CnosDb));
        QVERIFY(TimeSeriesDbaIsSupportedKind(DatabaseKind::VictoriaMetrics));
        QVERIFY(!TimeSeriesDbaIsSupportedKind(DatabaseKind::MySQL));

        QVERIFY(TimeSeriesDbaSupportsLiveSql(DatabaseKind::IoTDb));
        QVERIFY(TimeSeriesDbaSupportsLiveSql(DatabaseKind::QuestDb));
        QVERIFY(TimeSeriesDbaSupportsLiveSql(DatabaseKind::CnosDb));
        QVERIFY(TimeSeriesDbaSupportsLiveSql(DatabaseKind::InfluxDb3));
        QVERIFY(!TimeSeriesDbaSupportsLiveSql(DatabaseKind::InfluxDb));
        QVERIFY(!TimeSeriesDbaSupportsLiveSql(DatabaseKind::VictoriaMetrics));

        QCOMPARE(TimeSeriesDbaDefaultPort(DatabaseKind::IoTDb), 6667);
        QCOMPARE(TimeSeriesDbaDefaultPort(DatabaseKind::InfluxDb), 8086);
        QCOMPARE(TimeSeriesDbaDefaultPort(DatabaseKind::InfluxDb3), 8181);
        QCOMPARE(TimeSeriesDbaDefaultPort(DatabaseKind::QuestDb), 8812);
        QCOMPARE(TimeSeriesDbaDefaultPort(DatabaseKind::CnosDb), 8902);
        QCOMPARE(TimeSeriesDbaDefaultPort(DatabaseKind::VictoriaMetrics), 8428);

        QVERIFY(!TimeSeriesDbaEndpointsForKind(DatabaseKind::InfluxDb, QStringLiteral("myorg")).isEmpty());
        QVERIFY(!TimeSeriesDbaEndpointsForKind(DatabaseKind::InfluxDb3, QStringLiteral("metrics")).isEmpty());
        QVERIFY(!TimeSeriesDbaEndpointsForKind(DatabaseKind::VictoriaMetrics).isEmpty());
        QVERIFY(!TimeSeriesDbaEndpointsForKind(DatabaseKind::QuestDb).isEmpty());
        QVERIFY(!TimeSeriesDbaEndpointsForKind(DatabaseKind::CnosDb, QStringLiteral("public")).isEmpty());
        QVERIFY(!TimeSeriesDbaEndpointsForKind(DatabaseKind::IoTDb).isEmpty());

        ConnectionProfile qdb;
        qdb.driver = DatabaseKind::QuestDb;
        qdb.host = QStringLiteral("127.0.0.1");
        qdb.port = 8812;
        qdb.tls = false;
        QCOMPARE(TimeSeriesDbaBaseUrl(qdb), QStringLiteral("http://127.0.0.1:9000"));
    }

    void multiEngineSqlBuilders() {
        QCOMPARE(TimeSeriesDbaBuildClusterOverviewSql(DatabaseKind::IoTDb), QStringLiteral("SHOW CLUSTER;"));
        QCOMPARE(TimeSeriesDbaBuildRegionsOrStorageSql(DatabaseKind::IoTDb), QStringLiteral("SHOW REGIONS;"));
        QCOMPARE(TimeSeriesDbaBuildClusterOverviewSql(DatabaseKind::CnosDb), QStringLiteral("SHOW DATABASES;"));
        QVERIFY(TimeSeriesDbaBuildClusterOverviewSql(DatabaseKind::QuestDb).contains(QStringLiteral("tables()")));
        QVERIFY(TimeSeriesDbaBuildWalTablesSql(DatabaseKind::QuestDb).contains(QStringLiteral("wal_tables()")));
        QVERIFY(TimeSeriesDbaBuildClusterOverviewSql(DatabaseKind::InfluxDb).contains(QStringLiteral("/health")));
        QVERIFY(TimeSeriesDbaBuildClusterOverviewSql(DatabaseKind::VictoriaMetrics).contains(QStringLiteral("/api/v1/status/tsdb")));

        QCOMPARE(TimeSeriesDbaBuildShowTtlSql(DatabaseKind::IoTDb), QStringLiteral("SHOW ALL TTL;"));
        QCOMPARE(TimeSeriesDbaBuildShowTtlSql(DatabaseKind::IoTDb, QStringLiteral("root.sg")),
                 QStringLiteral("SHOW TTL ON root.sg;"));
        QCOMPARE(TimeSeriesDbaBuildSetTtlSql(DatabaseKind::IoTDb, QStringLiteral("root.sg"), QStringLiteral("7d")),
                 QStringLiteral("SET TTL TO root.sg 604800000;"));
        QCOMPARE(TimeSeriesDbaBuildSetTtlSql(DatabaseKind::IoTDb, QStringLiteral("root.sg"), QStringLiteral("INF")),
                 QStringLiteral("UNSET TTL FROM root.sg;"));
        QCOMPARE(TimeSeriesDbaBuildSetTtlSql(DatabaseKind::CnosDb, QStringLiteral("metrics"), QStringLiteral("30d")),
                 QStringLiteral("ALTER DATABASE \"metrics\" SET TTL '30d';"));
        QCOMPARE(TimeSeriesDbaBuildSetTtlSql(DatabaseKind::QuestDb, QStringLiteral("ticks"), QStringLiteral("7 DAYS")),
                 QStringLiteral("ALTER TABLE \"ticks\" SET TTL 7 DAYS;"));

        QCOMPARE(TimeSeriesDbaBuildDropPartitionSql(
                     DatabaseKind::QuestDb, QStringLiteral("ticks"), QStringLiteral("2026-01-01, 2026-01-02")),
                 QStringLiteral("ALTER TABLE \"ticks\" DROP PARTITION LIST '2026-01-01', '2026-01-02';"));

        QVERIFY(TimeSeriesDbaBuildCardinalityHints(DatabaseKind::InfluxDb, QStringLiteral("ops"), QStringLiteral("cpu"))
                    .contains(QStringLiteral("Tag")));
        QVERIFY(TimeSeriesDbaBuildCardinalityHints(DatabaseKind::VictoriaMetrics)
                    .contains(QStringLiteral("/api/v1/status/tsdb")));

        QCOMPARE(TimeSeriesDbaBuildFlushSql(DatabaseKind::IoTDb), QStringLiteral("FLUSH;"));
        QCOMPARE(TimeSeriesDbaBuildFlushSql(DatabaseKind::IoTDb, QStringLiteral("root.sg")),
                 QStringLiteral("FLUSH root.sg;"));
        QCOMPARE(TimeSeriesDbaBuildMergeSql(DatabaseKind::IoTDb, false), QStringLiteral("MERGE;"));
        QCOMPARE(TimeSeriesDbaBuildMergeSql(DatabaseKind::IoTDb, true), QStringLiteral("FULL MERGE;"));

        QCOMPARE(TimeSeriesDbaBuildResumeWalSql(DatabaseKind::QuestDb, QStringLiteral("trades")),
                 QStringLiteral("ALTER TABLE \"trades\" RESUME WAL;"));
        QCOMPARE(TimeSeriesDbaBuildResumeWalSql(DatabaseKind::QuestDb, QStringLiteral("trades"), QStringLiteral("42")),
                 QStringLiteral("ALTER TABLE \"trades\" RESUME WAL FROM TXN 42;"));
        QVERIFY(TimeSeriesDbaBuildCompactionPreviewSql(DatabaseKind::CnosDb, QStringLiteral("metrics"))
                    .contains(QStringLiteral("SHOW DATABASES;")));
        QCOMPARE(TimeSeriesDbaBuildCompactionPreviewSql(DatabaseKind::QuestDb, QStringLiteral("trades")),
                 QStringLiteral("ALTER TABLE \"trades\" SQUASH PARTITIONS;"));

        QCOMPARE(TimeSeriesDbaBuildActiveQueriesSql(DatabaseKind::IoTDb), QStringLiteral("SHOW QUERIES;"));
        QVERIFY(TimeSeriesDbaBuildActiveQueriesSql(DatabaseKind::QuestDb, 999).contains(QStringLiteral("LIMIT 500;")));
        QCOMPARE(TimeSeriesDbaBuildCancelQuerySql(DatabaseKind::IoTDb, QStringLiteral("q_123")),
                 QStringLiteral("KILL QUERY 'q_123';"));
        QCOMPARE(TimeSeriesDbaBuildCancelQuerySql(DatabaseKind::QuestDb, QStringLiteral("77")),
                 QStringLiteral("CANCEL QUERY 77;"));
        QCOMPARE(TimeSeriesDbaBuildCancelQuerySql(DatabaseKind::CnosDb, QStringLiteral("uuid-1")),
                 QStringLiteral("KILL QUERY 'uuid-1';"));
    }

    void validationRejections() {
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaQuoteSqlIdentifier(QString{}, DatabaseKind::QuestDb), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaQuoteSqlIdentifier(QStringLiteral("bad;tbl"), DatabaseKind::QuestDb), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaQuoteSqlIdentifier(QStringLiteral("bad\ntbl"), DatabaseKind::CnosDb), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaQuoteIotdbPath(QStringLiteral("db.sg")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaQuoteIotdbPath(QStringLiteral("root.sg;DROP")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaValidateDurationExpr(QStringLiteral("7d; DROP")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaValidatePartitionList(QStringLiteral("2026-01-01'; DROP TABLE x;--")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaBuildDropPartitionSql(DatabaseKind::InfluxDb, QStringLiteral("b"), QStringLiteral("2026-01-01")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaBuildResumeWalSql(DatabaseKind::IoTDb, QStringLiteral("root.sg")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaBuildResumeWalSql(DatabaseKind::QuestDb, QStringLiteral("t"), QStringLiteral("-5")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaBuildCancelQuerySql(DatabaseKind::QuestDb, QStringLiteral("abc")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            TimeSeriesDbaValidateQueryId(QStringLiteral("1; DROP")), std::runtime_error);
    }

    void queryResultParsers() {
        QueryResult iotNodes;
        iotNodes.columns = QStringList{
            QStringLiteral("NodeID"), QStringLiteral("NodeType"), QStringLiteral("Status"),
            QStringLiteral("InternalAddress"), QStringLiteral("InternalPort"), QStringLiteral("Version")};
        iotNodes.rows.append(QVector<QVariant>{
            1, QStringLiteral("DataNode"), QStringLiteral("Running"),
            QStringLiteral("10.0.0.1"), 10730, QStringLiteral("1.3.2")});
        const auto parsedNodes = TimeSeriesDbaParseClusterNodes(DatabaseKind::IoTDb, iotNodes);
        QCOMPARE(int(parsedNodes.size()), 1);
        QCOMPARE(parsedNodes.at(0).nodeId, QStringLiteral("1"));
        QCOMPARE(parsedNodes.at(0).role, QStringLiteral("DataNode"));
        QCOMPARE(parsedNodes.at(0).address, QStringLiteral("10.0.0.1:10730"));

        QueryResult qdbTables;
        qdbTables.columns = QStringList{
            QStringLiteral("table_name"), QStringLiteral("partitionBy"),
            QStringLiteral("walEnabled"), QStringLiteral("designatedTimestamp")};
        qdbTables.rows.append(QVector<QVariant>{
            QStringLiteral("trades"), QStringLiteral("DAY"), true, QStringLiteral("ts")});
        const auto parsedTables = TimeSeriesDbaParseStorageTables(DatabaseKind::QuestDb, qdbTables);
        QCOMPARE(int(parsedTables.size()), 1);
        QCOMPARE(parsedTables.at(0).name, QStringLiteral("trades"));
        QVERIFY(parsedTables.at(0).walEnabled);

        QueryResult cnosDbs;
        cnosDbs.columns = QStringList{QStringLiteral("Database"), QStringLiteral("TTL")};
        cnosDbs.rows.append(QVector<QVariant>{QStringLiteral("metrics"), QStringLiteral("30d")});
        const auto policies = TimeSeriesDbaParseTtlPolicies(DatabaseKind::CnosDb, cnosDbs);
        QCOMPARE(int(policies.size()), 1);
        QCOMPARE(policies.at(0).target, QStringLiteral("metrics"));
        QCOMPARE(policies.at(0).durationExpr, QStringLiteral("30d"));

        QueryResult walRes;
        walRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("suspended"),
            QStringLiteral("sequencerTxn"), QStringLiteral("writerTxn"),
            QStringLiteral("errorTag"), QStringLiteral("errorMessage")};
        walRes.rows.append(QVector<QVariant>{
            QStringLiteral("trades"), true, qint64(120), qint64(118),
            QStringLiteral("OUT_OF_DISK"), QStringLiteral("No space left")});
        const auto walItems = TimeSeriesDbaParseWalStatus(DatabaseKind::QuestDb, walRes);
        QCOMPARE(int(walItems.size()), 1);
        QCOMPARE(walItems.at(0).state, QStringLiteral("SUSPENDED"));
        QCOMPARE(walItems.at(0).sequencerTxn, qint64(120));

        QueryResult qRes;
        qRes.columns = QStringList{
            QStringLiteral("QueryId"), QStringLiteral("User"),
            QStringLiteral("State"), QStringLiteral("ElapsedTime"), QStringLiteral("Statement")};
        qRes.rows.append(QVector<QVariant>{
            QStringLiteral("q_9"), QStringLiteral("admin"), QStringLiteral("RUNNING"),
            QStringLiteral("1200ms"), QStringLiteral("SELECT 1 --token secret_val_xyz")});
        const auto active = TimeSeriesDbaParseActiveQueries(DatabaseKind::IoTDb, qRes);
        QCOMPARE(int(active.size()), 1);
        QVERIFY(!active.at(0).sqlOrQuery.contains(QStringLiteral("secret_val_xyz")));
        QVERIFY(active.at(0).sqlOrQuery.contains(QStringLiteral("<TOKEN>")));
    }

    void redactedCliAndCurlTemplates() {
        const QString redacted = TimeSeriesDbaRedactSecrets(
            QStringLiteral("cnosdb-cli -h 127.0.0.1 -P 8902 -p MySuperSecret -H \"Authorization: Bearer tok999\""));
        QVERIFY(redacted.contains(QStringLiteral("-P 8902")));
        QVERIFY(redacted.contains(QStringLiteral("-p <PASSWORD>")));
        QVERIFY(redacted.contains(QStringLiteral("Bearer <TOKEN>")));
        QVERIFY(!redacted.contains(QStringLiteral("MySuperSecret")));
        QVERIFY(!redacted.contains(QStringLiteral("tok999")));

        ConnectionProfile iot;
        iot.driver = DatabaseKind::IoTDb;
        iot.host = QStringLiteral("iot.local");
        iot.port = 6667;
        iot.user = QStringLiteral("root");
        iot.password = QStringLiteral("DO_NOT_LEAK_IOT");
        const QString iotCli = TimeSeriesDbaBuildExportCliTemplate(iot);
        QVERIFY(iotCli.contains(QStringLiteral("start-cli.sh")));
        QVERIFY(iotCli.contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(!iotCli.contains(QStringLiteral("DO_NOT_LEAK_IOT")));

        ConnectionProfile influx;
        influx.driver = DatabaseKind::InfluxDb;
        influx.host = QStringLiteral("influx.local");
        influx.port = 8086;
        influx.database = QStringLiteral("app");
        influx.password = QStringLiteral("DO_NOT_LEAK_INFLUX");
        const QString influxCli = TimeSeriesDbaBuildExportCliTemplate(influx);
        QVERIFY(influxCli.contains(QStringLiteral("influx query")));
        QVERIFY(influxCli.contains(QStringLiteral("<TOKEN>")));
        QVERIFY(!influxCli.contains(QStringLiteral("DO_NOT_LEAK_INFLUX")));
        const QString influxCurl = TimeSeriesDbaBuildCurlDiagnosticsTemplate(influx);
        QVERIFY(influxCurl.contains(QStringLiteral("curl ")));
        QVERIFY(influxCurl.contains(QStringLiteral("Token <TOKEN>")));
        QVERIFY(!influxCurl.contains(QStringLiteral("DO_NOT_LEAK_INFLUX")));

        ConnectionProfile cnos;
        cnos.driver = DatabaseKind::CnosDb;
        cnos.host = QStringLiteral("cnos.local");
        cnos.port = 8902;
        cnos.user = QStringLiteral("root");
        cnos.password = QStringLiteral("DO_NOT_LEAK_CNOS");
        const QString cnosCli = TimeSeriesDbaBuildExportCliTemplate(cnos);
        QVERIFY(cnosCli.contains(QStringLiteral("-P 8902")));
        QVERIFY(cnosCli.contains(QStringLiteral("-p <PASSWORD>")));
        QVERIFY(!cnosCli.contains(QStringLiteral("DO_NOT_LEAK_CNOS")));

        ConnectionProfile vm;
        vm.driver = DatabaseKind::VictoriaMetrics;
        vm.host = QStringLiteral("vm.local");
        vm.port = 8428;
        vm.password = QStringLiteral("DO_NOT_LEAK_VM");
        const QString vmCli = TimeSeriesDbaBuildExportCliTemplate(vm);
        QVERIFY(vmCli.contains(QStringLiteral("curl ")));
        QVERIFY(vmCli.contains(QStringLiteral("<TOKEN>")));
        QVERIFY(!vmCli.contains(QStringLiteral("DO_NOT_LEAK_VM")));
    }

    void dialogPagesPreviewsAndThemes() {
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };

        auto exerciseEngine = [&](DatabaseKind kind, const QString &name, int port) {
            ConnectionProfile profile;
            profile.name = name;
            profile.driver = kind;
            profile.host = QStringLiteral("127.0.0.1");
            profile.port = port;
            profile.user = QStringLiteral("dba");
            profile.database = QStringLiteral("metrics");
            profile.password = QStringLiteral("SECRET_SHOULD_NEVER_APPEAR");

            QPointer<ui::TimeSeriesToolsDialog> dlg(new ui::TimeSeriesToolsDialog(profile));
            QVERIFY(!dlg.isNull());
            QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

            auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("timeSeriesSidebar"));
            auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("timeSeriesPages"));
            auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("timeSeriesConsole"));
            QVERIFY(sidebar != nullptr);
            QVERIFY(pages != nullptr);
            QVERIFY(console != nullptr);
            QCOMPARE(pages->count(), 4);

            for (int i = 0; i < 4; ++i) {
                sidebar->setCurrentRow(i);
                QCOMPARE(pages->currentIndex(), i);
                QCOMPARE(dlg->currentPageIndex(), i);
            }

            dlg->switchToPage(0);
            auto *previewClusterBtn = dlg->findChild<QPushButton *>(QStringLiteral("timeSeriesPreviewClusterBtn"));
            QVERIFY(previewClusterBtn != nullptr);
            previewClusterBtn->click();
            QVERIFY(!console->toPlainText().isEmpty());

            if (kind == DatabaseKind::QuestDb) {
                dlg->switchToPage(1);
                dlg->setDropPartitionFormValues(QStringLiteral("ticks"), QStringLiteral("2026-01-01"));
                auto *dropBtn = dlg->findChild<QPushButton *>(QStringLiteral("timeSeriesPreviewDropPartitionBtn"));
                QVERIFY(dropBtn != nullptr);
                dropBtn->click();
                QVERIFY(console->toPlainText().contains(QStringLiteral("DROP PARTITION LIST '2026-01-01'")));

                dlg->switchToPage(2);
                dlg->setResumeWalFormValues(QStringLiteral("ticks"), QStringLiteral("9"));
                auto *walBtn = dlg->findChild<QPushButton *>(QStringLiteral("timeSeriesPreviewResumeWalBtn"));
                QVERIFY(walBtn != nullptr);
                walBtn->click();
                QVERIFY(console->toPlainText().contains(QStringLiteral("RESUME WAL FROM TXN 9")));
            }

            if (kind == DatabaseKind::IoTDb) {
                dlg->switchToPage(1);
                dlg->setTtlFormValues(QStringLiteral("root.sg"), QStringLiteral("7d"));
                auto *ttlBtn = dlg->findChild<QPushButton *>(QStringLiteral("timeSeriesPreviewTtlBtn"));
                QVERIFY(ttlBtn != nullptr);
                ttlBtn->click();
                QVERIFY(console->toPlainText().contains(QStringLiteral("SET TTL TO root.sg 604800000;")));
            }

            dlg->switchToPage(3);
            dlg->setExportFormValues(QStringLiteral("metrics"));
            auto *cliBtn = dlg->findChild<QPushButton *>(QStringLiteral("timeSeriesPreviewExportCliBtn"));
            auto *curlBtn = dlg->findChild<QPushButton *>(QStringLiteral("timeSeriesPreviewCurlBtn"));
            QVERIFY(cliBtn != nullptr);
            QVERIFY(curlBtn != nullptr);
            cliBtn->click();
            curlBtn->click();
            QVERIFY(!console->toPlainText().contains(QStringLiteral("SECRET_SHOULD_NEVER_APPEAR")));

            for (int t = 0; t < int(themes.size()); ++t) {
                setCurrentThemeId(themes.at(t));
                ui::notifyThemeRefreshes();
                dlg->refreshThemeStyles();
                QCoreApplication::processEvents();
            }

            dlg->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QVERIFY(dlg.isNull());
        };

        exerciseEngine(DatabaseKind::IoTDb, QStringLiteral("Test IoTDB"), 6667);
        exerciseEngine(DatabaseKind::QuestDb, QStringLiteral("Test QuestDB"), 8812);
        exerciseEngine(DatabaseKind::InfluxDb, QStringLiteral("Test InfluxDB"), 8086);

        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();
    }
};

QTEST_MAIN(TimeSeriesDbaTest)
#include "timeseries_dba_test.moc"
