// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/snowflake_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "snowflake_tools_dialog.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <limits>
#include <stdexcept>

using namespace quesail;

class SnowflakeDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void quotingAndSqlBuilders() {
        QCOMPARE(quoteSnowflakeDbaIdentifier(QStringLiteral("COMPUTE_WH")),
                 QStringLiteral("\"COMPUTE_WH\""));
        QCOMPARE(quoteSnowflakeDbaIdentifier(QStringLiteral("my\"db")),
                 QStringLiteral("\"my\"\"db\""));
        QCOMPARE(quoteSnowflakeDbaQualifiedName(
                     QStringLiteral("PROD"), QStringLiteral("PUBLIC"), QStringLiteral("ORDERS")),
                 QStringLiteral("\"PROD\".\"PUBLIC\".\"ORDERS\""));
        QCOMPARE(quoteSnowflakeDbaQualifiedName(
                     QString{}, QStringLiteral("PUBLIC"), QStringLiteral("ORDERS")),
                 QStringLiteral("\"PUBLIC\".\"ORDERS\""));
        QCOMPARE(quoteSnowflakeDbaQualifiedName(
                     QString{}, QString{}, QStringLiteral("ORDERS")),
                 QStringLiteral("\"ORDERS\""));
        QCOMPARE(quoteSnowflakeDbaLiteral(QStringLiteral("a'b\\c")),
                 QStringLiteral("'a''b\\\\c'"));
        QCOMPARE(quoteSnowflakeDbaQueryId(QStringLiteral("01b2c3d4-0001-2345-0000-000123456789")),
                 QStringLiteral("'01b2c3d4-0001-2345-0000-000123456789'"));
        QCOMPARE(quoteSnowflakeDbaWarehouseSize(QStringLiteral("x-small")),
                 QStringLiteral("'X-SMALL'"));
        QCOMPARE(quoteSnowflakeDbaWarehouseSize(QStringLiteral("2xlarge")),
                 QStringLiteral("'2XLARGE'"));

        // Page 0: Warehouses & Metering
        QCOMPARE(buildSnowflakeDbaShowWarehousesSql(), QStringLiteral("SHOW WAREHOUSES;"));
        QCOMPARE(buildSnowflakeDbaShowWarehousesSql(QStringLiteral("COMP_%")),
                 QStringLiteral("SHOW WAREHOUSES LIKE 'COMP_%';"));

        const QString meterSql = buildSnowflakeDbaMeteringHistorySql(
            QStringLiteral("BI'WH"), 999, 600);
        QVERIFY(meterSql.contains(QStringLiteral("SNOWFLAKE.ACCOUNT_USAGE.WAREHOUSE_METERING_HISTORY")));
        QVERIFY(meterSql.contains(QStringLiteral("DATEADD(day, -365, CURRENT_TIMESTAMP())")));
        QVERIFY(meterSql.contains(QStringLiteral("AND WAREHOUSE_NAME = 'BI''WH'")));
        QVERIFY(meterSql.contains(QStringLiteral("LIMIT 500;")));

        QCOMPARE(buildSnowflakeDbaAlterWarehouseSql(QStringLiteral("COMPUTE_WH"), QStringLiteral("suspend")),
                 QStringLiteral("ALTER WAREHOUSE \"COMPUTE_WH\" SUSPEND;"));
        QCOMPARE(buildSnowflakeDbaAlterWarehouseSql(QStringLiteral("COMPUTE_WH"), QStringLiteral("resume"), {}, true),
                 QStringLiteral("ALTER WAREHOUSE IF EXISTS \"COMPUTE_WH\" RESUME;"));
        QCOMPARE(buildSnowflakeDbaAlterWarehouseSql(
                     QStringLiteral("COMPUTE_WH"), QStringLiteral("SET_SIZE"), QStringLiteral("medium")),
                 QStringLiteral("ALTER WAREHOUSE \"COMPUTE_WH\" SET WAREHOUSE_SIZE = 'MEDIUM';"));

        // Page 1: Query History & Cancel
        const QString qhSql = buildSnowflakeDbaQueryHistorySql(
            QStringLiteral("ETL_WH"), QStringLiteral("ALICE"), 1500.0, 48, 50);
        QVERIFY(qhSql.contains(QStringLiteral("INFORMATION_SCHEMA.QUERY_HISTORY")));
        QVERIFY(qhSql.contains(QStringLiteral("DATEADD(hour, -48, CURRENT_TIMESTAMP())")));
        QVERIFY(qhSql.contains(QStringLiteral("WAREHOUSE_NAME = 'ETL_WH'")));
        QVERIFY(qhSql.contains(QStringLiteral("USER_NAME = 'ALICE'")));
        QVERIFY(qhSql.contains(QStringLiteral("TOTAL_ELAPSED_TIME >= 1500")));
        QVERIFY(qhSql.contains(QStringLiteral("LIMIT 50;")));

        QCOMPARE(buildSnowflakeDbaCancelQuerySql(QStringLiteral("01aabbcc-0000-1111-2222-333344445555")),
                 QStringLiteral("SELECT SYSTEM$CANCEL_QUERY('01aabbcc-0000-1111-2222-333344445555');"));

        // Page 2: Time Travel, Undrop & Clone
        QCOMPARE(buildSnowflakeDbaTimeTravelSelectSql(
                     QStringLiteral("DB1"), QStringLiteral("PUBLIC"), QStringLiteral("ORDERS"),
                     QStringLiteral("OFFSET"), QStringLiteral("-300"), 25),
                 QStringLiteral("SELECT * FROM \"DB1\".\"PUBLIC\".\"ORDERS\" AT(OFFSET => -300) LIMIT 25;"));
        QCOMPARE(buildSnowflakeDbaTimeTravelSelectSql(
                     QStringLiteral("DB1"), QStringLiteral("PUBLIC"), QStringLiteral("ORDERS"),
                     QStringLiteral("TIMESTAMP"), QStringLiteral("2026-01-15 10:30:00"), 10),
                 QStringLiteral("SELECT * FROM \"DB1\".\"PUBLIC\".\"ORDERS\" AT(TIMESTAMP => '2026-01-15 10:30:00'::TIMESTAMP_LTZ) LIMIT 10;"));
        QCOMPARE(buildSnowflakeDbaTimeTravelSelectSql(
                     QStringLiteral("DB1"), QStringLiteral("PUBLIC"), QStringLiteral("ORDERS"),
                     QStringLiteral("STATEMENT"), QStringLiteral("01b2c3d4-0001-2345-0000-000123456789"), 10),
                 QStringLiteral("SELECT * FROM \"DB1\".\"PUBLIC\".\"ORDERS\" BEFORE(STATEMENT => '01b2c3d4-0001-2345-0000-000123456789') LIMIT 10;"));

        QCOMPARE(buildSnowflakeDbaUndropSql(QStringLiteral("TABLE"), QStringLiteral("DB1"), QStringLiteral("S1"), QStringLiteral("T1")),
                 QStringLiteral("UNDROP TABLE \"DB1\".\"S1\".\"T1\";"));
        QCOMPARE(buildSnowflakeDbaUndropSql(QStringLiteral("SCHEMA"), QStringLiteral("DB1"), QString{}, QStringLiteral("S1")),
                 QStringLiteral("UNDROP SCHEMA \"DB1\".\"S1\";"));
        QCOMPARE(buildSnowflakeDbaUndropSql(QStringLiteral("DATABASE"), QString{}, QString{}, QStringLiteral("DB1")),
                 QStringLiteral("UNDROP DATABASE \"DB1\";"));

        QCOMPARE(buildSnowflakeDbaCloneSql(
                     QStringLiteral("TABLE"),
                     QStringLiteral("DB1"), QStringLiteral("S1"), QStringLiteral("T_CLONE"),
                     QStringLiteral("DB1"), QStringLiteral("S1"), QStringLiteral("T_SRC"),
                     QStringLiteral("OFFSET"), QStringLiteral("-600")),
                 QStringLiteral("CREATE TABLE \"DB1\".\"S1\".\"T_CLONE\" CLONE \"DB1\".\"S1\".\"T_SRC\" AT(OFFSET => -600);"));
        QCOMPARE(buildSnowflakeDbaCloneSql(
                     QStringLiteral("DATABASE"),
                     QString{}, QString{}, QStringLiteral("DB_CLONE"),
                     QString{}, QString{}, QStringLiteral("DB_SRC")),
                 QStringLiteral("CREATE DATABASE \"DB_CLONE\" CLONE \"DB_SRC\";"));

        // Page 3: Stage / Snowpipe / Task
        QCOMPARE(buildSnowflakeDbaShowStagesSql(), QStringLiteral("SHOW STAGES;"));
        QCOMPARE(buildSnowflakeDbaShowStagesSql(QStringLiteral("DB1"), QStringLiteral("PUBLIC")),
                 QStringLiteral("SHOW STAGES IN SCHEMA \"DB1\".\"PUBLIC\";"));
        QCOMPARE(buildSnowflakeDbaShowPipesSql(QStringLiteral("DB1")),
                 QStringLiteral("SHOW PIPES IN DATABASE \"DB1\";"));
        QCOMPARE(buildSnowflakeDbaShowTasksSql(QString{}, QStringLiteral("ETL")),
                 QStringLiteral("SHOW TASKS IN SCHEMA \"ETL\";"));
        QCOMPARE(buildSnowflakeDbaAlterTaskSql(
                     QStringLiteral("DB1"), QStringLiteral("ETL"), QStringLiteral("LOAD_TASK"), QStringLiteral("resume")),
                 QStringLiteral("ALTER TASK \"DB1\".\"ETL\".\"LOAD_TASK\" RESUME;"));
        QCOMPARE(buildSnowflakeDbaAlterTaskSql(
                     QStringLiteral("DB1"), QStringLiteral("ETL"), QStringLiteral("LOAD_TASK"), QStringLiteral("SUSPEND")),
                 QStringLiteral("ALTER TASK \"DB1\".\"ETL\".\"LOAD_TASK\" SUSPEND;"));
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteSnowflakeDbaIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteSnowflakeDbaIdentifier(QStringLiteral("   ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteSnowflakeDbaIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteSnowflakeDbaIdentifier(QString(256, QLatin1Char('a'))), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            quoteSnowflakeDbaQualifiedName(QStringLiteral("DB"), QString{}, QStringLiteral("TBL")),
            std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(quoteSnowflakeDbaQueryId(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteSnowflakeDbaQueryId(QStringLiteral("bad'id;DROP")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteSnowflakeDbaWarehouseSize(QStringLiteral("MEGA")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaAlterWarehouseSql(QStringLiteral("WH"), QStringLiteral("DROP")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaAlterWarehouseSql(QStringLiteral("WH"), QStringLiteral("SET_SIZE"), QString{}),
            std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaQueryHistorySql({}, {}, -1.0, 24, 10),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaQueryHistorySql({}, {}, std::numeric_limits<double>::quiet_NaN(), 24, 10),
            std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaTimeTravelSelectSql(
                QStringLiteral("DB"), QStringLiteral("S"), QStringLiteral("T"),
                QStringLiteral("NONE"), QStringLiteral("-10")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaTimeTravelSelectSql(
                QStringLiteral("DB"), QStringLiteral("S"), QStringLiteral("T"),
                QStringLiteral("OFFSET"), QStringLiteral("60")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaTimeTravelSelectSql(
                QStringLiteral("DB"), QStringLiteral("S"), QStringLiteral("T"),
                QStringLiteral("TIMESTAMP"), QStringLiteral("not-a-timestamp")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaTimeTravelSelectSql(
                QStringLiteral("DB"), QStringLiteral("S"), QStringLiteral("T"),
                QStringLiteral("INVALID"), QStringLiteral("x")),
            std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaUndropSql(QStringLiteral("VIEW"), QStringLiteral("DB"), QStringLiteral("S"), QStringLiteral("V")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildSnowflakeDbaAlterTaskSql(QStringLiteral("DB"), QStringLiteral("S"), QStringLiteral("T"), QStringLiteral("DROP")),
            std::runtime_error);
    }

    void queryResultParsers() {
        // Warehouses
        QueryResult whRes;
        whRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("state"), QStringLiteral("type"),
            QStringLiteral("size"), QStringLiteral("min_cluster_count"), QStringLiteral("max_cluster_count"),
            QStringLiteral("started_clusters"), QStringLiteral("running"), QStringLiteral("queued"),
            QStringLiteral("is_default"), QStringLiteral("is_current"), QStringLiteral("auto_suspend"),
            QStringLiteral("auto_resume"), QStringLiteral("owner"), QStringLiteral("comment")};
        whRes.rows.append(QVector<QVariant>{
            QStringLiteral("COMPUTE_WH"), QStringLiteral("STARTED"), QStringLiteral("STANDARD"),
            QStringLiteral("SMALL"), 1, 3, 2, 5, 1, QStringLiteral("Y"), QStringLiteral("Y"),
            qint64(300), true, QStringLiteral("SYSADMIN"), QStringLiteral("Analytics WH")});
        const auto whs = parseSnowflakeDbaWarehouses(whRes);
        QCOMPARE(int(whs.size()), 1);
        QCOMPARE(whs.at(0).name, QStringLiteral("COMPUTE_WH"));
        QCOMPARE(whs.at(0).maxClusterCount, 3);
        QVERIFY(whs.at(0).isDefault);
        QVERIFY(whs.at(0).autoResume);

        // Metering History
        QueryResult meterRes;
        meterRes.columns = QStringList{
            QStringLiteral("START_TIME"), QStringLiteral("END_TIME"),
            QStringLiteral("WAREHOUSE_NAME"), QStringLiteral("CREDITS_USED"),
            QStringLiteral("CREDITS_USED_COMPUTE"), QStringLiteral("CREDITS_USED_CLOUD_SERVICES")};
        meterRes.rows.append(QVector<QVariant>{
            QStringLiteral("2026-01-01 00:00:00"), QStringLiteral("2026-01-01 01:00:00"),
            QStringLiteral("COMPUTE_WH"), 1.25, 1.15, 0.10});
        const auto meters = parseSnowflakeDbaMeteringHistory(meterRes);
        QCOMPARE(int(meters.size()), 1);
        QCOMPARE(meters.at(0).creditsUsed, 1.25);

        // Query History
        QueryResult qhRes;
        qhRes.columns = QStringList{
            QStringLiteral("QUERY_ID"), QStringLiteral("QUERY_TEXT"),
            QStringLiteral("DATABASE_NAME"), QStringLiteral("SCHEMA_NAME"),
            QStringLiteral("WAREHOUSE_NAME"), QStringLiteral("USER_NAME"),
            QStringLiteral("EXECUTION_STATUS"), QStringLiteral("TOTAL_ELAPSED_TIME"),
            QStringLiteral("BYTES_SCANNED"), QStringLiteral("ROWS_PRODUCED"),
            QStringLiteral("CREDITS_USED_CLOUD_SERVICES")};
        qhRes.rows.append(QVector<QVariant>{
            QStringLiteral("01b2c3d4-0001"), QStringLiteral("SELECT * FROM ORDERS"),
            QStringLiteral("PROD"), QStringLiteral("PUBLIC"), QStringLiteral("COMPUTE_WH"),
            QStringLiteral("ALICE"), QStringLiteral("SUCCESS"), qint64(4200),
            qint64(1048576), qint64(500), 0.0025});
        const auto qhs = parseSnowflakeDbaQueryHistory(qhRes);
        QCOMPARE(int(qhs.size()), 1);
        QCOMPARE(qhs.at(0).totalElapsedMs, qint64(4200));
        QCOMPARE(qhs.at(0).bytesScanned, qint64(1048576));

        // Stages
        QueryResult stRes;
        stRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("database_name"), QStringLiteral("schema_name"),
            QStringLiteral("url"), QStringLiteral("owner"), QStringLiteral("type"),
            QStringLiteral("cloud"), QStringLiteral("region"), QStringLiteral("storage_integration"),
            QStringLiteral("comment")};
        stRes.rows.append(QVector<QVariant>{
            QStringLiteral("S3_RAW"), QStringLiteral("PROD"), QStringLiteral("INGEST"),
            QStringLiteral("s3://bucket/raw/"), QStringLiteral("SYSADMIN"), QStringLiteral("EXTERNAL"),
            QStringLiteral("AWS"), QStringLiteral("us-west-2"), QStringLiteral("S3_INT"), QStringLiteral("Raw zone")});
        const auto stages = parseSnowflakeDbaStages(stRes);
        QCOMPARE(int(stages.size()), 1);
        QCOMPARE(stages.at(0).storageIntegration, QStringLiteral("S3_INT"));

        // Pipes
        QueryResult pRes;
        pRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("database_name"), QStringLiteral("schema_name"),
            QStringLiteral("owner"), QStringLiteral("definition"), QStringLiteral("notification_channel"),
            QStringLiteral("comment"), QStringLiteral("created_on")};
        pRes.rows.append(QVector<QVariant>{
            QStringLiteral("EVENTS_PIPE"), QStringLiteral("PROD"), QStringLiteral("INGEST"),
            QStringLiteral("SYSADMIN"), QStringLiteral("COPY INTO EVENTS FROM @S3_RAW"),
            QStringLiteral("arn:aws:sqs:us-west-2:123:pipe"), QString{}, QStringLiteral("2026-01-01")});
        const auto pipes = parseSnowflakeDbaPipes(pRes);
        QCOMPARE(int(pipes.size()), 1);
        QCOMPARE(pipes.at(0).name, QStringLiteral("EVENTS_PIPE"));

        // Tasks
        QueryResult tRes;
        tRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("database_name"), QStringLiteral("schema_name"),
            QStringLiteral("owner"), QStringLiteral("warehouse"), QStringLiteral("schedule"),
            QStringLiteral("state"), QStringLiteral("predecessors"), QStringLiteral("definition"),
            QStringLiteral("comment"), QStringLiteral("created_on")};
        tRes.rows.append(QVector<QVariant>{
            QStringLiteral("LOAD_TASK"), QStringLiteral("PROD"), QStringLiteral("ETL"),
            QStringLiteral("SYSADMIN"), QStringLiteral("ETL_WH"), QStringLiteral("5 MINUTE"),
            QStringLiteral("started"), QString{}, QStringLiteral("CALL RUN_ETL()"),
            QStringLiteral("Hourly ETL"), QStringLiteral("2026-01-01")});
        const auto tasks = parseSnowflakeDbaTasks(tRes);
        QCOMPARE(int(tasks.size()), 1);
        QCOMPARE(tasks.at(0).state, QStringLiteral("started"));
        QCOMPARE(tasks.at(0).warehouse, QStringLiteral("ETL_WH"));
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test Snowflake");
        profile.driver = DatabaseKind::Snowflake;
        profile.host = QStringLiteral("xy12345.us-west-2.snowflakecomputing.com");
        profile.port = 443;
        profile.user = QStringLiteral("DBA_USER");
        profile.database = QStringLiteral("PROD");

        QPointer<ui::SnowflakeToolsDialog> dlg(new ui::SnowflakeToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("snowflakeSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("snowflakePages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("snowflakeConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0 preview buttons
        dlg->switchToPage(0);
        dlg->setAlterWarehouseFormValues(QStringLiteral("COMPUTE_WH"), QStringLiteral("LARGE"), true);
        auto *previewWhBtn = dlg->findChild<QPushButton *>(QStringLiteral("snowflakePreviewAlterWhBtn"));
        QVERIFY(previewWhBtn != nullptr);
        previewWhBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("ALTER WAREHOUSE IF EXISTS \"COMPUTE_WH\" SET WAREHOUSE_SIZE = 'LARGE';")));

        // Page 1 preview button
        dlg->switchToPage(1);
        dlg->setCancelQueryId(QStringLiteral("01b2c3d4-0001-2345-0000-000123456789"));
        auto *previewCancelBtn = dlg->findChild<QPushButton *>(QStringLiteral("snowflakePreviewCancelQueryBtn"));
        QVERIFY(previewCancelBtn != nullptr);
        previewCancelBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("SELECT SYSTEM$CANCEL_QUERY('01b2c3d4-0001-2345-0000-000123456789');")));

        // Page 2 preview buttons
        dlg->switchToPage(2);
        dlg->setTimeTravelFormValues(
            QStringLiteral("PROD"), QStringLiteral("PUBLIC"), QStringLiteral("ORDERS"),
            QStringLiteral("OFFSET"), QStringLiteral("-300"));
        auto *previewTtBtn = dlg->findChild<QPushButton *>(QStringLiteral("snowflakePreviewTimeTravelBtn"));
        QVERIFY(previewTtBtn != nullptr);
        previewTtBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("SELECT * FROM \"PROD\".\"PUBLIC\".\"ORDERS\" AT(OFFSET => -300)")));

        dlg->setUndropFormValues(
            QStringLiteral("TABLE"), QStringLiteral("PROD"), QStringLiteral("PUBLIC"), QStringLiteral("ORDERS"));
        auto *previewUndropBtn = dlg->findChild<QPushButton *>(QStringLiteral("snowflakePreviewUndropBtn"));
        QVERIFY(previewUndropBtn != nullptr);
        previewUndropBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("UNDROP TABLE \"PROD\".\"PUBLIC\".\"ORDERS\";")));

        dlg->setCloneFormValues(
            QStringLiteral("TABLE"),
            QStringLiteral("PROD"), QStringLiteral("PUBLIC"), QStringLiteral("ORDERS_BAK"),
            QStringLiteral("PROD"), QStringLiteral("PUBLIC"), QStringLiteral("ORDERS"),
            QStringLiteral("OFFSET"), QStringLiteral("-600"));
        auto *previewCloneBtn = dlg->findChild<QPushButton *>(QStringLiteral("snowflakePreviewCloneBtn"));
        QVERIFY(previewCloneBtn != nullptr);
        previewCloneBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("CREATE TABLE \"PROD\".\"PUBLIC\".\"ORDERS_BAK\" CLONE \"PROD\".\"PUBLIC\".\"ORDERS\" AT(OFFSET => -600);")));

        // Page 3 preview buttons
        dlg->switchToPage(3);
        dlg->setAlterTaskFormValues(QStringLiteral("PROD"), QStringLiteral("ETL"), QStringLiteral("LOAD_TASK"));
        auto *previewTaskBtn = dlg->findChild<QPushButton *>(QStringLiteral("snowflakePreviewAlterTaskBtn"));
        QVERIFY(previewTaskBtn != nullptr);
        previewTaskBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("ALTER TASK \"PROD\".\"ETL\".\"LOAD_TASK\" RESUME;")));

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

QTEST_MAIN(SnowflakeDbaTest)
#include "snowflake_dba_test.moc"
