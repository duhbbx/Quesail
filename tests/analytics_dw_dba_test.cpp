// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "analytics_dw_tools_dialog.hpp"
#include "quesail/analytics_dw_dba.hpp"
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

class AnalyticsDwDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineClassificationAndQuoting() {
        QVERIFY(isAnalyticsDwDbaKind(DatabaseKind::Databend));
        QVERIFY(isAnalyticsDwDbaKind(DatabaseKind::Vertica));
        QVERIFY(isAnalyticsDwDbaKind(DatabaseKind::Teradata));
        QVERIFY(isAnalyticsDwDbaKind(DatabaseKind::Exasol));
        QVERIFY(!isAnalyticsDwDbaKind(DatabaseKind::PostgreSQL));

        QCOMPARE(analyticsDwDbaEngineForKind(DatabaseKind::Databend), AnalyticsDwDbaEngine::Databend);
        QCOMPARE(analyticsDwDbaEngineForKind(DatabaseKind::Vertica), AnalyticsDwDbaEngine::Vertica);
        QCOMPARE(analyticsDwDbaEngineForKind(DatabaseKind::Teradata), AnalyticsDwDbaEngine::Teradata);
        QCOMPARE(analyticsDwDbaEngineForKind(DatabaseKind::Exasol), AnalyticsDwDbaEngine::Exasol);

        QCOMPARE(analyticsDwDbaEngineKey(AnalyticsDwDbaEngine::Databend), QStringLiteral("databend"));
        QCOMPARE(analyticsDwDbaEngineDisplayName(AnalyticsDwDbaEngine::Exasol), QStringLiteral("Exasol"));

        QCOMPARE(quoteAnalyticsDwDbaIdentifier(AnalyticsDwDbaEngine::Databend, QStringLiteral("my`tbl")),
                 QStringLiteral("`my``tbl`"));
        QCOMPARE(quoteAnalyticsDwDbaIdentifier(AnalyticsDwDbaEngine::Vertica, QStringLiteral("my\"tbl")),
                 QStringLiteral("\"my\"\"tbl\""));
        QCOMPARE(quoteAnalyticsDwDbaQualifiedName(AnalyticsDwDbaEngine::Teradata,
                                                  QStringLiteral("sales"),
                                                  QStringLiteral("orders")),
                 QStringLiteral("\"sales\".\"orders\""));
    }

    void sqlBuildersForAllFourEngines() {
        // Page 0: Nodes & Resources
        QVERIFY(buildAnalyticsDwDbaNodesSql(AnalyticsDwDbaEngine::Databend, 20)
                    .contains(QStringLiteral("system.clusters")));
        QVERIFY(buildAnalyticsDwDbaResourcesSql(AnalyticsDwDbaEngine::Databend, QStringLiteral("wh1"), 999)
                    .contains(QStringLiteral("system.warehouses")));
        QVERIFY(buildAnalyticsDwDbaResourcesSql(AnalyticsDwDbaEngine::Databend, QStringLiteral("wh1"), 999)
                    .contains(QStringLiteral("LIMIT 500;")));

        QVERIFY(buildAnalyticsDwDbaNodesSql(AnalyticsDwDbaEngine::Vertica, 10)
                    .contains(QStringLiteral("FROM NODES")));
        QVERIFY(buildAnalyticsDwDbaResourcesSql(AnalyticsDwDbaEngine::Vertica, QStringLiteral("general"), 10)
                    .contains(QStringLiteral("FROM RESOURCE_POOLS")));

        QVERIFY(buildAnalyticsDwDbaNodesSql(AnalyticsDwDbaEngine::Teradata, 15)
                    .contains(QStringLiteral("DBC.DiskSpaceV")));
        QVERIFY(buildAnalyticsDwDbaResourcesSql(AnalyticsDwDbaEngine::Teradata, QStringLiteral("DW"), 15)
                    .contains(QStringLiteral("SUM(CurrentPerm)")));

        QVERIFY(buildAnalyticsDwDbaNodesSql(AnalyticsDwDbaEngine::Exasol, 25)
                    .contains(QStringLiteral("EXA_LOADAVG")));
        QVERIFY(buildAnalyticsDwDbaResourcesSql(AnalyticsDwDbaEngine::Exasol, {}, 25)
                    .contains(QStringLiteral("EXA_LOADAVG")));

        // Page 1: Storage & Optimize
        const QString dbFuse = buildAnalyticsDwDbaStorageSql(
            AnalyticsDwDbaEngine::Databend, QStringLiteral("analytics"), QStringLiteral("events"), 30);
        QVERIFY(dbFuse.contains(QStringLiteral("FUSE_SNAPSHOT('analytics', 'events')")));
        QCOMPARE(buildAnalyticsDwDbaOptimizeSql(
                     AnalyticsDwDbaEngine::Databend, QStringLiteral("analytics"), QStringLiteral("events"), false),
                 QStringLiteral("OPTIMIZE TABLE `analytics`.`events` COMPACT;"));
        QCOMPARE(buildAnalyticsDwDbaOptimizeSql(
                     AnalyticsDwDbaEngine::Databend, QStringLiteral("analytics"), QStringLiteral("events"), true),
                 QStringLiteral("OPTIMIZE TABLE `analytics`.`events` COMPACT SEGMENT;"));

        QVERIFY(buildAnalyticsDwDbaStorageSql(
                    AnalyticsDwDbaEngine::Vertica, QStringLiteral("public"), QStringLiteral("fact"), 20)
                    .contains(QStringLiteral("PROJECTION_STORAGE")));
        QCOMPARE(buildAnalyticsDwDbaOptimizeSql(
                     AnalyticsDwDbaEngine::Vertica, QStringLiteral("public"), QStringLiteral("fact"), false),
                 QStringLiteral("SELECT DO_TM_TASK('mergeout', 'public.fact');"));
        QCOMPARE(buildAnalyticsDwDbaOptimizeSql(
                     AnalyticsDwDbaEngine::Vertica, {}, {}, false),
                 QStringLiteral("SELECT DO_TM_TASK('mergeout');"));

        QVERIFY(buildAnalyticsDwDbaStorageSql(
                    AnalyticsDwDbaEngine::Teradata, QStringLiteral("DW"), QStringLiteral("FACT"), 20)
                    .contains(QStringLiteral("DBC.TableSizeV")));
        QVERIFY(buildAnalyticsDwDbaOptimizeSql(
                    AnalyticsDwDbaEngine::Teradata, QStringLiteral("DW"), QStringLiteral("FACT"), false)
                    .contains(QStringLiteral("COLLECT STATISTICS ON \"DW\".\"FACT\";")));

        QVERIFY(buildAnalyticsDwDbaStorageSql(
                    AnalyticsDwDbaEngine::Exasol, QStringLiteral("MART"), QStringLiteral("SALES"), 20)
                    .contains(QStringLiteral("EXA_DBA_OBJECT_SIZES")));
        QCOMPARE(buildAnalyticsDwDbaOptimizeSql(
                     AnalyticsDwDbaEngine::Exasol, QStringLiteral("MART"), QStringLiteral("SALES"), false),
                 QStringLiteral("REORGANIZE TABLE \"MART\".\"SALES\";"));
        QCOMPARE(buildAnalyticsDwDbaOptimizeSql(
                     AnalyticsDwDbaEngine::Exasol, QStringLiteral("MART"), {}, false),
                 QStringLiteral("REORGANIZE SCHEMA \"MART\";"));
        QCOMPARE(buildAnalyticsDwDbaOptimizeSql(
                     AnalyticsDwDbaEngine::Exasol, {}, {}, false),
                 QStringLiteral("REORGANIZE DATABASE;"));

        // Page 2: Slow Queries & Session Kill
        QVERIFY(buildAnalyticsDwDbaSessionsSql(AnalyticsDwDbaEngine::Databend, 2.5, 50)
                    .contains(QStringLiteral("system.processes")));
        QCOMPARE(buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine::Databend, QStringLiteral("q-123:abc")),
                 QStringLiteral("KILL QUERY 'q-123:abc';"));

        QVERIFY(buildAnalyticsDwDbaSessionsSql(AnalyticsDwDbaEngine::Vertica, 0.0, 50)
                    .contains(QStringLiteral("FROM SESSIONS")));
        QCOMPARE(buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine::Vertica, QStringLiteral("v_node0001-123:45")),
                 QStringLiteral("SELECT CLOSE_SESSION('v_node0001-123:45');"));

        QVERIFY(buildAnalyticsDwDbaSessionsSql(AnalyticsDwDbaEngine::Teradata, 10.0, 50)
                    .contains(QStringLiteral("DBC.QryLogV")));
        QCOMPARE(buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine::Teradata, QStringLiteral("1025:6789")),
                 QStringLiteral("ABORT SESSION 1025:6789;"));

        QVERIFY(buildAnalyticsDwDbaSessionsSql(AnalyticsDwDbaEngine::Exasol, 0.0, 50)
                    .contains(QStringLiteral("EXA_DBA_SESSIONS")));
        QCOMPARE(buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine::Exasol, QStringLiteral("42001")),
                 QStringLiteral("KILL SESSION 42001;"));

        // Page 3: Statistics & Redacted Export Templates
        QCOMPARE(buildAnalyticsDwDbaAnalyzeStatsSql(
                     AnalyticsDwDbaEngine::Databend, QStringLiteral("db"), QStringLiteral("t")),
                 QStringLiteral("ANALYZE TABLE `db`.`t`;"));
        QCOMPARE(buildAnalyticsDwDbaAnalyzeStatsSql(
                     AnalyticsDwDbaEngine::Vertica, QStringLiteral("s"), QStringLiteral("t"), QStringList{QStringLiteral("c1")}),
                 QStringLiteral("SELECT ANALYZE_STATISTICS('s.t.c1');"));
        QCOMPARE(buildAnalyticsDwDbaAnalyzeStatsSql(
                     AnalyticsDwDbaEngine::Teradata, QStringLiteral("dw"), QStringLiteral("fact"),
                     QStringList{QStringLiteral("k1"), QStringLiteral("k2")}),
                 QStringLiteral("COLLECT STATISTICS COLUMN (\"k1\", \"k2\") ON \"dw\".\"fact\";"));
        QCOMPARE(buildAnalyticsDwDbaAnalyzeStatsSql(
                     AnalyticsDwDbaEngine::Exasol, QStringLiteral("mart"), QStringLiteral("orders")),
                 QStringLiteral("ANALYZE TABLE \"mart\".\"orders\";"));

        AnalyticsDwDbaExportSpec spec;
        spec.schemaName = QStringLiteral("mart");
        spec.tableName = QStringLiteral("orders");
        spec.targetPath = QStringLiteral("s3://bucket/out/?aws_secret_key=supersecret&db_password=mysecret");
        spec.format = QStringLiteral("parquet");
        spec.host = QStringLiteral("dw.internal");
        spec.port = 8563;
        spec.user = QStringLiteral("etl_user");
        spec.database = QStringLiteral("mart");
        spec.remoteTarget = true;

        const QString dbSql = buildAnalyticsDwDbaExportSqlTemplate(AnalyticsDwDbaEngine::Databend, spec);
        QVERIFY(dbSql.contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(!dbSql.contains(QStringLiteral("supersecret")));
        QVERIFY(!dbSql.contains(QStringLiteral("mysecret")));

        const QString exaSql = buildAnalyticsDwDbaExportSqlTemplate(AnalyticsDwDbaEngine::Exasol, spec);
        QVERIFY(exaSql.contains(QStringLiteral("IDENTIFIED BY '<PASSWORD>'")));
        QVERIFY(!exaSql.contains(QStringLiteral("supersecret")));

        const QString tdCli = buildAnalyticsDwDbaExportCliTemplate(AnalyticsDwDbaEngine::Teradata, spec);
        QVERIFY(tdCli.contains(QStringLiteral(".LOGON dw.internal/etl_user,<PASSWORD>;")));
        QVERIFY(!tdCli.contains(QStringLiteral("mysecret")));

        const QString redacted = redactAnalyticsDwDbaSecrets(
            QStringLiteral("db_password=abc123 aws_secret_key='xyz' --password secretpass"));
        QVERIFY(!redacted.contains(QStringLiteral("abc123")));
        QVERIFY(!redacted.contains(QStringLiteral("xyz")));
        QVERIFY(!redacted.contains(QStringLiteral("secretpass")));
        QVERIFY(redacted.contains(QStringLiteral("<PASSWORD>")));
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(
            quoteAnalyticsDwDbaIdentifier(AnalyticsDwDbaEngine::Databend, QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            quoteAnalyticsDwDbaIdentifier(AnalyticsDwDbaEngine::Vertica, QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            quoteAnalyticsDwDbaIdentifier(AnalyticsDwDbaEngine::Exasol, QString(129, QLatin1Char('a'))), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaOptimizeSql(AnalyticsDwDbaEngine::Databend, QStringLiteral("db"), QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaSessionsSql(AnalyticsDwDbaEngine::Databend, -1.0, 10), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaSessionsSql(AnalyticsDwDbaEngine::Teradata, std::numeric_limits<double>::quiet_NaN(), 10),
            std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine::Databend, QStringLiteral("id'; DROP TABLE t;")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine::Vertica, QStringLiteral("bad session")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine::Teradata, QStringLiteral("abc:123")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine::Exasol, QStringLiteral("0")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine::Exasol, QStringLiteral("-5")),
            std::runtime_error);

        AnalyticsDwDbaExportSpec badSpec;
        badSpec.schemaName = QStringLiteral("dw");
        badSpec.tableName = QStringLiteral("orders");
        badSpec.format = QStringLiteral("exe");
        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaExportSqlTemplate(AnalyticsDwDbaEngine::Databend, badSpec), std::runtime_error);

        badSpec.format = QStringLiteral("csv");
        badSpec.targetPath = QStringLiteral("a.csv; rm -rf /");
        QVERIFY_EXCEPTION_THROWN(
            buildAnalyticsDwDbaExportCliTemplate(AnalyticsDwDbaEngine::Vertica, badSpec), std::runtime_error);
    }

    void queryResultParsersForAllFourEngines() {
        // Nodes
        QueryResult dbNodes;
        dbNodes.columns = QStringList{QStringLiteral("name"), QStringLiteral("host"),
                                      QStringLiteral("port"), QStringLiteral("priority"),
                                      QStringLiteral("version")};
        dbNodes.rows.append(QVector<QVariant>{QStringLiteral("node1"), QStringLiteral("10.0.0.1"),
                                              8000, 1, QStringLiteral("v1.2.600")});
        const auto parsedDbNodes = parseAnalyticsDwDbaNodes(AnalyticsDwDbaEngine::Databend, dbNodes);
        QCOMPARE(int(parsedDbNodes.size()), 1);
        QCOMPARE(parsedDbNodes.at(0).address, QStringLiteral("10.0.0.1:8000"));

        QueryResult vNodes;
        vNodes.columns = QStringList{QStringLiteral("node_name"), QStringLiteral("node_type"),
                                     QStringLiteral("node_address"), QStringLiteral("node_state"),
                                     QStringLiteral("export_address")};
        vNodes.rows.append(QVector<QVariant>{QStringLiteral("v_node0001"), QStringLiteral("PERMANENT"),
                                             QStringLiteral("10.1.0.2"), QStringLiteral("UP"),
                                             QStringLiteral("10.1.0.2")});
        QCOMPARE(parseAnalyticsDwDbaNodes(AnalyticsDwDbaEngine::Vertica, vNodes).at(0).state,
                 QStringLiteral("UP"));

        // Resources
        QueryResult tdRes;
        tdRes.columns = QStringList{QStringLiteral("DatabaseName"), QStringLiteral("CurrentPerm"),
                                    QStringLiteral("MaxPerm"), QStringLiteral("PeakPerm"),
                                    QStringLiteral("CurrentSpool")};
        tdRes.rows.append(QVector<QVariant>{QStringLiteral("DW_PROD"), qint64(2048),
                                            qint64(8192), qint64(4096), qint64(512)});
        const auto parsedTdRes = parseAnalyticsDwDbaResources(AnalyticsDwDbaEngine::Teradata, tdRes);
        QCOMPARE(int(parsedTdRes.size()), 1);
        QCOMPARE(parsedTdRes.at(0).name, QStringLiteral("DW_PROD"));

        // Storage
        QueryResult exaStorage;
        exaStorage.columns = QStringList{QStringLiteral("root_name"), QStringLiteral("object_name"),
                                         QStringLiteral("object_type"), QStringLiteral("raw_object_size"),
                                         QStringLiteral("mem_object_size")};
        exaStorage.rows.append(QVector<QVariant>{QStringLiteral("MART"), QStringLiteral("ORDERS"),
                                                 QStringLiteral("TABLE"), qint64(102400), qint64(32768)});
        const auto parsedExaStorage = parseAnalyticsDwDbaStorage(AnalyticsDwDbaEngine::Exasol, exaStorage);
        QCOMPARE(int(parsedExaStorage.size()), 1);
        QCOMPARE(parsedExaStorage.at(0).usedBytes, qint64(32768));

        // Sessions
        QueryResult exaSess;
        exaSess.columns = QStringList{QStringLiteral("session_id"), QStringLiteral("user_name"),
                                      QStringLiteral("client"), QStringLiteral("status"),
                                      QStringLiteral("duration"), QStringLiteral("sql_text")};
        exaSess.rows.append(QVector<QVariant>{qint64(7788), QStringLiteral("analyst"),
                                              QStringLiteral("Quesail"), QStringLiteral("EXECUTE SQL"),
                                              QStringLiteral("00:01:12"), QStringLiteral("SELECT 1")});
        const auto parsedExaSess = parseAnalyticsDwDbaSessions(AnalyticsDwDbaEngine::Exasol, exaSess);
        QCOMPARE(int(parsedExaSess.size()), 1);
        QCOMPARE(parsedExaSess.at(0).sessionOrQueryId, QStringLiteral("7788"));
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test Vertica");
        profile.driver = DatabaseKind::Vertica;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 5433;
        profile.user = QStringLiteral("dbadmin");
        profile.database = QStringLiteral("mart");

        QPointer<ui::AnalyticsDwToolsDialog> dlg(new ui::AnalyticsDwToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(dlg->engine(), AnalyticsDwDbaEngine::Vertica);

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("analyticsDwSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("analyticsDwPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("analyticsDwConsole"));
        auto *engineBadge = dlg->findChild<QLabel *>(QStringLiteral("analyticsDwEngineBadge"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(engineBadge != nullptr);
        QCOMPARE(engineBadge->text(), QStringLiteral("Vertica"));
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 1 optimize preview
        dlg->switchToPage(1);
        dlg->setStorageFormValues(QStringLiteral("mart"), QStringLiteral("sales"), false);
        auto *optBtn = dlg->findChild<QPushButton *>(QStringLiteral("analyticsDwPreviewOptimizeBtn"));
        QVERIFY(optBtn != nullptr);
        optBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("DO_TM_TASK('mergeout', 'mart.sales')")));

        // Page 2 kill session preview
        dlg->switchToPage(2);
        dlg->setKillSessionId(QStringLiteral("v_node0001-99:12"));
        auto *killBtn = dlg->findChild<QPushButton *>(QStringLiteral("analyticsDwPreviewKillSessionBtn"));
        QVERIFY(killBtn != nullptr);
        killBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("CLOSE_SESSION('v_node0001-99:12')")));

        // Page 3 redacted export preview
        dlg->switchToPage(3);
        dlg->setExportFormValues(QStringLiteral("mart"), QStringLiteral("sales"),
                                 QStringLiteral("s3://bucket/sales/"), QStringLiteral("parquet"), false);
        auto *cliBtn = dlg->findChild<QPushButton *>(QStringLiteral("analyticsDwPreviewExportCliBtn"));
        QVERIFY(cliBtn != nullptr);
        cliBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("vsql -h 127.0.0.1 -p 5433 -U dbadmin")));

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

QTEST_MAIN(AnalyticsDwDbaTest)
#include "analytics_dw_dba_test.moc"
