// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/saphana_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "saphana_tools_dialog.hpp"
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

class SapHanaDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void identifierQuotingAndSqlBuilders() {
        QCOMPARE(quoteSapHanaIdentifier(QStringLiteral("ORDERS")), QStringLiteral("\"ORDERS\""));
        QCOMPARE(quoteSapHanaIdentifier(QStringLiteral("my\"tbl")), QStringLiteral("\"my\"\"tbl\""));

        // Page 0: Memory & Service Watermarks
        const QString svcMemSql = buildSapHanaServiceMemorySql(999);
        QVERIFY(svcMemSql.contains(QStringLiteral("SYS.M_SERVICE_MEMORY")));
        QVERIFY(svcMemSql.contains(QStringLiteral("EFFECTIVE_ALLOCATION_LIMIT")));
        QVERIFY(svcMemSql.contains(QStringLiteral("TOTAL_MEMORY_USED_PEAK_SIZE")));
        QVERIFY(svcMemSql.contains(QStringLiteral("LIMIT 500;")));

        const QString hostSql = buildSapHanaHostResourceSql(0);
        QVERIFY(hostSql.contains(QStringLiteral("SYS.M_HOST_RESOURCE_UTILIZATION")));
        QVERIFY(hostSql.contains(QStringLiteral("SYS.M_DISK_USAGE")));
        QVERIFY(hostSql.contains(QStringLiteral("LIMIT 1;")));

        const QString dbSql = buildSapHanaDatabaseOverviewSql();
        QVERIFY(dbSql.contains(QStringLiteral("SYS.M_DATABASE")));
        QVERIFY(dbSql.contains(QStringLiteral("ACTIVE_STATUS")));

        // Page 1: Column Store & Delta Merge
        const QString csSql = buildSapHanaCsTablesSql(
            QStringLiteral("SAP'ABAP1"), QStringLiteral("MARA"), 80);
        QVERIFY(csSql.contains(QStringLiteral("SYS.M_CS_TABLES")));
        QVERIFY(csSql.contains(QStringLiteral("SCHEMA_NAME = 'SAP''ABAP1'")));
        QVERIFY(csSql.contains(QStringLiteral("TABLE_NAME = 'MARA'")));
        QVERIFY(csSql.contains(QStringLiteral("DELTA_RATIO_PCT")));
        QVERIFY(csSql.contains(QStringLiteral("LIMIT 80;")));

        const QString dmSql = buildSapHanaDeltaMergeStatsSql(
            QStringLiteral("SALES"), QStringLiteral("ITEMS"), true, 40);
        QVERIFY(dmSql.contains(QStringLiteral("SYS.M_DELTA_MERGE_STATISTICS")));
        QVERIFY(dmSql.contains(QStringLiteral("SUCCESS = 'FALSE'")));
        QVERIFY(dmSql.contains(QStringLiteral("LIMIT 40;")));

        QCOMPARE(buildSapHanaMergeDeltaSql(QStringLiteral("SALES"), QStringLiteral("ORDERS")),
                 QStringLiteral("MERGE DELTA OF \"SALES\".\"ORDERS\";"));
        QCOMPARE(buildSapHanaMergeDeltaSql(QStringLiteral("S\"1"), QStringLiteral("T1"), true, true),
                 QStringLiteral("MERGE DELTA OF \"S\"\"1\".\"T1\" WITH PARAMETERS ('MEMORY_MERGE' = 'ON', 'FORCE_MERGE' = 'ON');"));
        QCOMPARE(buildSapHanaUnloadTableSql(QStringLiteral("SALES"), QStringLiteral("ORDERS")),
                 QStringLiteral("UNLOAD \"SALES\".\"ORDERS\";"));
        QCOMPARE(buildSapHanaLoadTableSql(QStringLiteral("SALES"), QStringLiteral("ORDERS")),
                 QStringLiteral("LOAD \"SALES\".\"ORDERS\" ALL;"));

        // Page 2: Blocked Tx & Expensive SQL
        const QString blkSql = buildSapHanaBlockedTransactionsSql(25);
        QVERIFY(blkSql.contains(QStringLiteral("SYS.M_BLOCKED_TRANSACTIONS")));
        QVERIFY(blkSql.contains(QStringLiteral("LOCK_OWNER_CONNECTION_ID")));
        QVERIFY(blkSql.contains(QStringLiteral("LIMIT 25;")));

        const QString expSql = buildSapHanaExpensiveStatementsSql(
            QStringLiteral("ANALYTICS"), 12.5, 30);
        QVERIFY(expSql.contains(QStringLiteral("SYS.M_EXPENSIVE_STATEMENTS")));
        QVERIFY(expSql.contains(QStringLiteral("SCHEMA_NAME = 'ANALYTICS'")));
        QVERIFY(expSql.contains(QStringLiteral("DURATION_MICROSEC >= 12500")));
        QVERIFY(expSql.contains(QStringLiteral("LIMIT 30;")));

        QCOMPARE(buildSapHanaCancelSessionSql(300421),
                 QStringLiteral("ALTER SYSTEM CANCEL SESSION '300421';"));
        QCOMPARE(buildSapHanaDisconnectSessionSql(300421),
                 QStringLiteral("ALTER SYSTEM DISCONNECT SESSION '300421';"));

        // Page 3: Backup Catalog & Wizard
        const QString catAllSql = buildSapHanaBackupCatalogSql(QStringLiteral("all"), 20);
        QVERIFY(catAllSql.contains(QStringLiteral("SYS.M_BACKUP_CATALOG")));
        QVERIFY(!catAllSql.contains(QStringLiteral("WHERE LOWER(c.ENTRY_TYPE_NAME)")));
        QVERIFY(catAllSql.contains(QStringLiteral("LIMIT 20;")));

        const QString catFullSql = buildSapHanaBackupCatalogSql(
            QStringLiteral("complete data backup"), 10);
        QVERIFY(catFullSql.contains(QStringLiteral("LOWER(c.ENTRY_TYPE_NAME) = 'complete data backup'")));

        QCOMPARE(buildSapHanaBackupDataSql(QStringLiteral("/hana/backup/COMPLETE_01")),
                 QStringLiteral("BACKUP DATA USING FILE ('/hana/backup/COMPLETE_01');"));
        QCOMPARE(buildSapHanaBackupIncrementalSql(
                     QStringLiteral("/hana/backup/INCR_01"), QStringLiteral("nightly"), true),
                 QStringLiteral("BACKUP DATA INCREMENTAL USING FILE ('/hana/backup/INCR_01') COMMENT 'nightly' ASYNCHRONOUS;"));
        QCOMPARE(buildSapHanaSavepointSql(),
                 QStringLiteral("ALTER SYSTEM SAVEPOINT;"));
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteSapHanaIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteSapHanaIdentifier(QStringLiteral("   ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteSapHanaIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteSapHanaIdentifier(QString(128, QLatin1Char('A'))), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildSapHanaCsTablesSql(QStringLiteral("S\t1")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaDeltaMergeStatsSql(QStringLiteral("S"), QStringLiteral("T\r1")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaMergeDeltaSql(QString{}, QStringLiteral("T")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaUnloadTableSql(QStringLiteral("S"), QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaLoadTableSql(QStringLiteral("S"), QStringLiteral("   ")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildSapHanaExpensiveStatementsSql(QString{}, -1.0, 10), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaExpensiveStatementsSql(
                                     QString{}, std::numeric_limits<double>::quiet_NaN(), 10),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaExpensiveStatementsSql(
                                     QString{}, std::numeric_limits<double>::infinity(), 10),
                                 std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildSapHanaCancelSessionSql(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaCancelSessionSql(-99), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaDisconnectSessionSql(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaDisconnectSessionSql(-5), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildSapHanaBackupCatalogSql(QStringLiteral("drop table")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaBackupDataSql(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaBackupDataSql(QStringLiteral("/tmp/bkp;DROP")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaBackupDataSql(QStringLiteral("/tmp/bkp"), QStringLiteral("password=123")),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaBackupIncrementalSql(QStringLiteral("/tmp/secret_key_bkp")),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaBackupDataSql(QStringLiteral("/tmp/bkp"), QStringLiteral("IDENTIFIED BY x")),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaBackupDataSql(QStringLiteral("/tmp/bkp"), QStringLiteral("access_key demo")),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSapHanaBackupDataSql(QStringLiteral("/tmp/bkp"), QStringLiteral("note;drop")),
                                 std::runtime_error);
    }

    void queryResultParsers() {
        // M_SERVICE_MEMORY (effectivePct fallback calculation)
        QueryResult svcRes;
        svcRes.columns = QStringList{
            QStringLiteral("HOST"), QStringLiteral("PORT"), QStringLiteral("SERVICE_NAME"),
            QStringLiteral("EFFECTIVE_ALLOCATION_LIMIT"), QStringLiteral("ALLOCATION_LIMIT"),
            QStringLiteral("TOTAL_MEMORY_USED_SIZE"), QStringLiteral("HEAP_MEMORY_USED_SIZE"),
            QStringLiteral("SHARED_MEMORY_USED_SIZE"), QStringLiteral("CODE_SIZE"),
            QStringLiteral("STACK_SIZE"), QStringLiteral("TOTAL_MEMORY_USED_PEAK_SIZE")};
        svcRes.rows.append(QVector<QVariant>{
            QStringLiteral("hana01"), 30003, QStringLiteral("indexserver"),
            qint64(1000), qint64(2000), qint64(250), qint64(200),
            qint64(50), qint64(10), qint64(5), qint64(400)});
        const auto svcRows = parseSapHanaServiceMemory(svcRes);
        QCOMPARE(int(svcRows.size()), 1);
        QCOMPARE(svcRows.at(0).serviceName, QStringLiteral("indexserver"));
        QCOMPARE(svcRows.at(0).effectivePct, 25.0);
        QCOMPARE(svcRows.at(0).totalMemoryUsedPeakSize, qint64(400));

        // M_HOST_RESOURCE_UTILIZATION (CPU/Mem/Disk fallback calculation)
        QueryResult hostRes;
        hostRes.columns = QStringList{
            QStringLiteral("HOST"), QStringLiteral("SNAPSHOT_TIME"),
            QStringLiteral("USED_PHYSICAL_MEMORY"), QStringLiteral("FREE_PHYSICAL_MEMORY"),
            QStringLiteral("TOTAL_CPU_USER_TIME"), QStringLiteral("TOTAL_CPU_SYSTEM_TIME"),
            QStringLiteral("TOTAL_CPU_IDLE_TIME"),
            QStringLiteral("TOTAL_DISK_SIZE"), QStringLiteral("USED_DISK_SIZE")};
        hostRes.rows.append(QVector<QVariant>{
            QStringLiteral("hana01"), QStringLiteral("2026-01-01 12:00:00"),
            qint64(300), qint64(100),
            qint64(30), qint64(10), qint64(60),
            qint64(1000), qint64(650)});
        const auto hostRows = parseSapHanaHostResource(hostRes);
        QCOMPARE(int(hostRows.size()), 1);
        QCOMPARE(hostRows.at(0).cpuPct, 40.0);
        QCOMPARE(hostRows.at(0).memPct, 75.0);
        QCOMPARE(hostRows.at(0).diskPct, 65.0);

        // M_DATABASE
        QueryResult dbRes;
        dbRes.columns = QStringList{
            QStringLiteral("DATABASE_NAME"), QStringLiteral("DESCRIPTION"),
            QStringLiteral("ACTIVE_STATUS"), QStringLiteral("ACTIVE_STATUS_DETAILS"),
            QStringLiteral("OS_USER"), QStringLiteral("OS_GROUP"),
            QStringLiteral("RESTART_MODE"), QStringLiteral("FALLIBLE")};
        dbRes.rows.append(QVector<QVariant>{
            QStringLiteral("HXE"), QStringLiteral("Tenant DB"),
            QStringLiteral("YES"), QString{}, QStringLiteral("hxeadm"),
            QStringLiteral("sapsys"), QStringLiteral("DEFAULT"), QStringLiteral("false")});
        const auto dbRows = parseSapHanaDatabaseOverview(dbRes);
        QCOMPARE(int(dbRows.size()), 1);
        QCOMPARE(dbRows.at(0).databaseName, QStringLiteral("HXE"));
        QVERIFY(!dbRows.at(0).fallible);

        // M_CS_TABLES (delta ratio fallback)
        QueryResult csRes;
        csRes.columns = QStringList{
            QStringLiteral("SCHEMA_NAME"), QStringLiteral("TABLE_NAME"),
            QStringLiteral("PART_ID"), QStringLiteral("MEMORY_SIZE_IN_TOTAL"),
            QStringLiteral("MEMORY_SIZE_IN_MAIN"), QStringLiteral("MEMORY_SIZE_IN_DELTA"),
            QStringLiteral("RECORD_COUNT"), QStringLiteral("LOADED"), QStringLiteral("LAST_MERGE_TIME")};
        csRes.rows.append(QVector<QVariant>{
            QStringLiteral("SALES"), QStringLiteral("ORDERS"), 1,
            qint64(1000), qint64(800), qint64(200),
            qint64(50000), QStringLiteral("FULL"), QStringLiteral("2026-01-01 10:00:00")});
        const auto csRows = parseSapHanaCsTables(csRes);
        QCOMPARE(int(csRows.size()), 1);
        QCOMPARE(csRows.at(0).deltaRatioPct, 20.0);
        QCOMPARE(csRows.at(0).loaded, QStringLiteral("FULL"));

        // M_DELTA_MERGE_STATISTICS
        QueryResult dmRes;
        dmRes.columns = QStringList{
            QStringLiteral("SCHEMA_NAME"), QStringLiteral("TABLE_NAME"),
            QStringLiteral("TYPE"), QStringLiteral("MOTIVATION"),
            QStringLiteral("EXECUTION_TIME"), QStringLiteral("SUCCESS"),
            QStringLiteral("MERGED_DELTA_RECORDS"), QStringLiteral("MEMORY_MERGE"),
            QStringLiteral("ERROR_DESCRIPTION")};
        dmRes.rows.append(QVector<QVariant>{
            QStringLiteral("SALES"), QStringLiteral("ORDERS"),
            QStringLiteral("MERGE"), QStringLiteral("AUTO"),
            qint64(420), QStringLiteral("TRUE"), qint64(12000),
            QStringLiteral("FALSE"), QString{}});
        const auto dmRows = parseSapHanaDeltaMergeStats(dmRes);
        QCOMPARE(int(dmRows.size()), 1);
        QVERIFY(dmRows.at(0).success);
        QVERIFY(!dmRows.at(0).memoryMerge);
        QCOMPARE(dmRows.at(0).mergedDeltaRecords, qint64(12000));

        // M_BLOCKED_TRANSACTIONS
        QueryResult blkRes;
        blkRes.columns = QStringList{
            QStringLiteral("BLOCKED_CONNECTION_ID"), QStringLiteral("LOCK_OWNER_CONNECTION_ID"),
            QStringLiteral("LOCK_TYPE"), QStringLiteral("LOCK_MODE"),
            QStringLiteral("WAITING_SCHEMA_NAME"), QStringLiteral("WAITING_OBJECT_NAME"),
            QStringLiteral("BLOCKED_TIME"), QStringLiteral("WAIT_SECONDS")};
        blkRes.rows.append(QVector<QVariant>{
            qint64(300101), qint64(300055), QStringLiteral("RECORD_LOCK"),
            QStringLiteral("EXCLUSIVE"), QStringLiteral("SALES"),
            QStringLiteral("ORDERS"), QStringLiteral("2026-01-01 11:59:00"), 60.5});
        const auto blkRows = parseSapHanaBlockedTransactions(blkRes);
        QCOMPARE(int(blkRows.size()), 1);
        QCOMPARE(blkRows.at(0).lockOwnerConnectionId, qint64(300055));
        QCOMPARE(blkRows.at(0).waitSeconds, 60.5);

        // M_EXPENSIVE_STATEMENTS (durationMs fallback)
        QueryResult expRes;
        expRes.columns = QStringList{
            QStringLiteral("STATEMENT_HASH"), QStringLiteral("CONNECTION_ID"),
            QStringLiteral("USER_NAME"), QStringLiteral("SCHEMA_NAME"),
            QStringLiteral("OPERATION"), QStringLiteral("DURATION_MICROSEC"),
            QStringLiteral("MEMORY_SIZE"), QStringLiteral("RECORDS"),
            QStringLiteral("STATEMENT_STRING"), QStringLiteral("ERROR_CODE")};
        expRes.rows.append(QVector<QVariant>{
            QStringLiteral("hash01"), qint64(300777), QStringLiteral("SYSTEM"),
            QStringLiteral("SALES"), QStringLiteral("SELECT"),
            qint64(250000), qint64(1048576), qint64(999),
            QStringLiteral("SELECT * FROM ORDERS"), 0});
        const auto expRows = parseSapHanaExpensiveStatements(expRes);
        QCOMPARE(int(expRows.size()), 1);
        QCOMPARE(expRows.at(0).durationMs, 250.0);
        QCOMPARE(expRows.at(0).connectionId, qint64(300777));

        // M_BACKUP_CATALOG
        QueryResult bkpRes;
        bkpRes.columns = QStringList{
            QStringLiteral("BACKUP_ID"), QStringLiteral("ENTRY_TYPE_NAME"),
            QStringLiteral("BACKUP_DESTINATION_TYPE"), QStringLiteral("STATE_NAME"),
            QStringLiteral("SYS_START_TIME"), QStringLiteral("SYS_END_TIME"),
            QStringLiteral("SIZE_BYTES"), QStringLiteral("COMMENT")};
        bkpRes.rows.append(QVector<QVariant>{
            qint64(1700000001LL), QStringLiteral("complete data backup"),
            QStringLiteral("file"), QStringLiteral("successful"),
            QStringLiteral("2026-01-01 02:00:00"), QStringLiteral("2026-01-01 02:15:00"),
            qint64(4294967296LL), QStringLiteral("nightly full")});
        const auto bkpRows = parseSapHanaBackupCatalog(bkpRes);
        QCOMPARE(int(bkpRows.size()), 1);
        QCOMPARE(bkpRows.at(0).backupId, qint64(1700000001LL));
        QCOMPARE(bkpRows.at(0).stateName, QStringLiteral("successful"));
        QCOMPARE(bkpRows.at(0).sizeBytes, qint64(4294967296LL));
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test SAP HANA");
        profile.driver = DatabaseKind::SapHana;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 30015;
        profile.database = QStringLiteral("HXE");
        profile.user = QStringLiteral("SYSTEM");

        QPointer<ui::SapHanaToolsDialog> dlg(new ui::SapHanaToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("sapHanaSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("sapHanaPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("sapHanaConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0 preview
        dlg->switchToPage(0);
        auto *svcPreviewBtn = dlg->findChild<QPushButton *>(QStringLiteral("sapHanaPreviewServiceMemBtn"));
        QVERIFY(svcPreviewBtn != nullptr);
        svcPreviewBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("SYS.M_SERVICE_MEMORY")));

        // Page 1 previews
        dlg->switchToPage(1);
        dlg->setCsActionTarget(QStringLiteral("SALES"), QStringLiteral("ORDERS"), true, false);
        auto *mergeBtn = dlg->findChild<QPushButton *>(QStringLiteral("sapHanaPreviewMergeDeltaBtn"));
        auto *unloadBtn = dlg->findChild<QPushButton *>(QStringLiteral("sapHanaPreviewUnloadBtn"));
        auto *loadBtn = dlg->findChild<QPushButton *>(QStringLiteral("sapHanaPreviewLoadBtn"));
        QVERIFY(mergeBtn != nullptr && unloadBtn != nullptr && loadBtn != nullptr);
        mergeBtn->click();
        unloadBtn->click();
        loadBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("MERGE DELTA OF \"SALES\".\"ORDERS\" WITH PARAMETERS ('MEMORY_MERGE' = 'ON');")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("UNLOAD \"SALES\".\"ORDERS\";")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("LOAD \"SALES\".\"ORDERS\" ALL;")));

        // Page 2 previews
        dlg->switchToPage(2);
        dlg->setSessionTargetId(301234);
        auto *cancelSessBtn = dlg->findChild<QPushButton *>(QStringLiteral("sapHanaPreviewCancelSessionBtn"));
        auto *discSessBtn = dlg->findChild<QPushButton *>(QStringLiteral("sapHanaPreviewDisconnectSessionBtn"));
        QVERIFY(cancelSessBtn != nullptr && discSessBtn != nullptr);
        cancelSessBtn->click();
        discSessBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("ALTER SYSTEM CANCEL SESSION '301234';")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("ALTER SYSTEM DISCONNECT SESSION '301234';")));

        // Page 3 previews
        dlg->switchToPage(3);
        dlg->setBackupWizardValues(QStringLiteral("/hana/backup/DAILY"), QStringLiteral("ops check"), true);
        auto *fullBtn = dlg->findChild<QPushButton *>(QStringLiteral("sapHanaPreviewBackupFullBtn"));
        auto *incrBtn = dlg->findChild<QPushButton *>(QStringLiteral("sapHanaPreviewBackupIncrBtn"));
        auto *spBtn = dlg->findChild<QPushButton *>(QStringLiteral("sapHanaPreviewSavepointBtn"));
        QVERIFY(fullBtn != nullptr && incrBtn != nullptr && spBtn != nullptr);
        fullBtn->click();
        incrBtn->click();
        spBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("BACKUP DATA USING FILE ('/hana/backup/DAILY') COMMENT 'ops check' ASYNCHRONOUS;")));
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("BACKUP DATA INCREMENTAL USING FILE ('/hana/backup/DAILY') COMMENT 'ops check' ASYNCHRONOUS;")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("ALTER SYSTEM SAVEPOINT;")));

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

QTEST_MAIN(SapHanaDbaTest)
#include "saphana_dba_test.moc"
