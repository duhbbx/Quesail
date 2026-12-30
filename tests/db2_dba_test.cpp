// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "db2_tools_dialog.hpp"
#include "quesail/db2_dba.hpp"
#include "quesail/ui_theme.hpp"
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

class Db2DbaTest final : public QObject {
    Q_OBJECT

private slots:
    void identifierQuotingAndSqlBuilders() {
        QCOMPARE(quoteDb2Identifier(QStringLiteral("ORDERS")), QStringLiteral("\"ORDERS\""));
        QCOMPARE(quoteDb2Identifier(QStringLiteral("my\"tbl")), QStringLiteral("\"my\"\"tbl\""));
        QCOMPARE(quoteDb2StringLiteral(QStringLiteral("a'b")), QStringLiteral("'a''b'"));

        const QString tbspAdm = buildDb2TablespaceUtilizationSql(QStringLiteral("users"), 999);
        QVERIFY(tbspAdm.contains(QStringLiteral("SYSIBMADM.TBSP_UTILIZATION")));
        QVERIFY(tbspAdm.contains(QStringLiteral("LIKE UPPER('%users%')")));
        QVERIFY(tbspAdm.contains(QStringLiteral("FETCH FIRST 500 ROWS ONLY;")));

        const QString tbspMon = buildDb2MonGetTablespaceSql(QStringLiteral("userspace1"), 0);
        QVERIFY(tbspMon.contains(QStringLiteral("MON_GET_TABLESPACE('USERSPACE1', -2)")));
        QVERIFY(tbspMon.contains(QStringLiteral("FETCH FIRST 1 ROWS ONLY;")));

        const QString bpSql = buildDb2BufferpoolSql(QStringLiteral("ibmdefaultbp"), 25);
        QVERIFY(bpSql.contains(QStringLiteral("MON_GET_BUFFERPOOL('IBMDEFAULTBP', -2)")));
        QVERIFY(bpSql.contains(QStringLiteral("DATA_HIT_RATIO_PCT")));
        QVERIFY(bpSql.contains(QStringLiteral("OVERALL_HIT_RATIO_PCT")));
        QVERIFY(bpSql.contains(QStringLiteral("FETCH FIRST 25 ROWS ONLY;")));

        Db2TablespaceResizeOptions alterOpts;
        alterOpts.tbspName = QStringLiteral("USERSPACE1");
        alterOpts.action = Db2TablespaceResizeAction::Extend;
        alterOpts.sizeValue = 512;
        alterOpts.sizeUnit = QStringLiteral("m");
        alterOpts.allContainers = true;
        QCOMPARE(buildDb2AlterTablespaceSql(alterOpts),
                 QStringLiteral("ALTER TABLESPACE \"USERSPACE1\" EXTEND (ALL 512 M);"));
        alterOpts.action = Db2TablespaceResizeAction::Resize;
        alterOpts.allContainers = false;
        QCOMPARE(buildDb2AlterTablespaceSql(alterOpts),
                 QStringLiteral("ALTER TABLESPACE \"USERSPACE1\" RESIZE (512 M);"));

        const QString lwAdm = buildDb2LockWaitsSql(40);
        QVERIFY(lwAdm.contains(QStringLiteral("SYSIBMADM.LOCKWAITS")));
        QVERIFY(lwAdm.contains(QStringLiteral("FETCH FIRST 40 ROWS ONLY;")));

        const QString lwMon = buildDb2MonGetLockWaitSql(30);
        QVERIFY(lwMon.contains(QStringLiteral("MON_GET_APPL_LOCKWAIT(NULL, -2)")));
        QVERIFY(lwMon.contains(QStringLiteral("FETCH FIRST 30 ROWS ONLY;")));

        const QString connSql = buildDb2ConnectionsSql(QStringLiteral("db2inst1"), 80);
        QVERIFY(connSql.contains(QStringLiteral("MON_GET_CONNECTION(NULL, -2)")));
        QVERIFY(connSql.contains(QStringLiteral("SESSION_AUTH_ID")));
        QVERIFY(connSql.contains(QStringLiteral("FETCH FIRST 80 ROWS ONLY;")));

        QCOMPARE(buildDb2ForceApplicationSql(1234),
                 QStringLiteral("CALL SYSPROC.ADMIN_CMD('FORCE APPLICATION (1234)');"));
        QCOMPARE(buildDb2ForceApplicationCli(1234),
                 QStringLiteral("db2 \"force application (1234)\""));

        const QString scanSql = buildDb2TableMaintenanceScanSql(QStringLiteral("APP"), 14, 7.5, 60);
        QVERIFY(scanSql.contains(QStringLiteral("SYSCAT.TABLES")));
        QVERIFY(scanSql.contains(QStringLiteral("CURRENT TIMESTAMP - 14 DAYS")));
        QVERIFY(scanSql.contains(QStringLiteral(">= 7.50")));
        QVERIFY(scanSql.contains(QStringLiteral("FETCH FIRST 60 ROWS ONLY;")));

        Db2RunstatsOptions rs;
        rs.tabSchema = QStringLiteral("APP");
        rs.tabName = QStringLiteral("ORDERS");
        QCOMPARE(buildDb2RunstatsSql(rs),
                 QStringLiteral("CALL SYSPROC.ADMIN_CMD('RUNSTATS ON TABLE \"APP\".\"ORDERS\" WITH DISTRIBUTION AND DETAILED INDEXES ALL ALLOW WRITE ACCESS');"));

        Db2ReorgOptions ro;
        ro.tabSchema = QStringLiteral("APP");
        ro.tabName = QStringLiteral("ORDERS");
        ro.inplace = true;
        QCOMPARE(buildDb2ReorgTableSql(ro),
                 QStringLiteral("CALL SYSPROC.ADMIN_CMD('REORG TABLE \"APP\".\"ORDERS\" INPLACE ALLOW WRITE ACCESS');"));

        ro.indexesOnly = true;
        QCOMPARE(buildDb2ReorgTableSql(ro),
                 QStringLiteral("CALL SYSPROC.ADMIN_CMD('REORG INDEXES ALL FOR TABLE \"APP\".\"ORDERS\" ALLOW WRITE ACCESS');"));

        const QString histSql = buildDb2BackupHistorySql(20);
        QVERIFY(histSql.contains(QStringLiteral("SYSIBMADM.DB_HISTORY")));
        QVERIFY(histSql.contains(QStringLiteral("OPERATION IN ('B', 'R')")));
        QVERIFY(histSql.contains(QStringLiteral("FETCH FIRST 20 ROWS ONLY;")));
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteDb2Identifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteDb2Identifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteDb2Identifier(QString(129, QLatin1Char('A'))), std::runtime_error);

        Db2TablespaceResizeOptions badTbsp;
        badTbsp.tbspName = QStringLiteral("USERSPACE1");
        badTbsp.sizeValue = 0;
        QVERIFY_EXCEPTION_THROWN(buildDb2AlterTablespaceSql(badTbsp), std::runtime_error);
        badTbsp.sizeValue = 100;
        badTbsp.sizeUnit = QStringLiteral("TB");
        QVERIFY_EXCEPTION_THROWN(buildDb2AlterTablespaceSql(badTbsp), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildDb2ForceApplicationSql(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDb2ForceApplicationSql(-7), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDb2ForceApplicationCli(0), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildDb2TableMaintenanceScanSql(QString{}, 7, -1.0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildDb2TableMaintenanceScanSql(QString{}, 7, std::numeric_limits<double>::quiet_NaN()),
            std::runtime_error);

        Db2BackupCommandOptions badBak;
        badBak.database = QStringLiteral("SAMPLE");
        badBak.targetDir = QStringLiteral("/backup");
        badBak.incremental = true;
        badBak.delta = true;
        QVERIFY_EXCEPTION_THROWN(buildDb2BackupCli(badBak), std::runtime_error);

        badBak.incremental = false;
        badBak.delta = false;
        badBak.targetDir = QStringLiteral("/backup;rm -rf /");
        QVERIFY_EXCEPTION_THROWN(buildDb2BackupCli(badBak), std::runtime_error);

        Db2RestoreCommandOptions badRest;
        badRest.database = QStringLiteral("SAMPLE");
        badRest.sourceDir = QStringLiteral("/backup");
        badRest.takenAt = QStringLiteral("2026-01-01");
        QVERIFY_EXCEPTION_THROWN(buildDb2RestoreCli(badRest), std::runtime_error);

        Db2MoveCommandOptions badMove;
        badMove.database = QStringLiteral("SAMPLE");
        badMove.action = QStringLiteral("drop");
        QVERIFY_EXCEPTION_THROWN(buildDb2MoveCli(badMove), std::runtime_error);

        Db2DataTransferOptions badTx;
        badTx.mode = QStringLiteral("IMPORT");
        badTx.tabName = QStringLiteral("ORDERS");
        badTx.filePath = QStringLiteral("/tmp/a.del");
        QVERIFY_EXCEPTION_THROWN(buildDb2ExportLoadCli(badTx), std::runtime_error);
        badTx.mode = QStringLiteral("LOAD");
        badTx.fileFormat = QStringLiteral("CSV");
        QVERIFY_EXCEPTION_THROWN(buildDb2ExportLoadCli(badTx), std::runtime_error);
    }

    void redactedCliWizardGeneration() {
        Db2BackupCommandOptions bak;
        bak.database = QStringLiteral("PRODDB");
        bak.user = QStringLiteral("db2inst1");
        bak.targetDir = QStringLiteral("/var/db2/backup");
        const QString bakCli = buildDb2BackupCli(bak);
        QVERIFY(bakCli.contains(QStringLiteral("db2 backup db PRODDB")));
        QVERIFY(bakCli.contains(QStringLiteral("user db2inst1 using <PASSWORD>")));
        QVERIFY(bakCli.contains(QStringLiteral("online")));
        QVERIFY(bakCli.contains(QStringLiteral("compress include logs")));

        Db2RestoreCommandOptions rest;
        rest.database = QStringLiteral("PRODDB");
        rest.user = QStringLiteral("db2inst1");
        rest.sourceDir = QStringLiteral("/var/db2/backup");
        rest.takenAt = QStringLiteral("20261224010203");
        rest.targetDatabase = QStringLiteral("TESTDB");
        const QString restCli = buildDb2RestoreCli(rest);
        QVERIFY(restCli.contains(QStringLiteral("db2 restore db PRODDB")));
        QVERIFY(restCli.contains(QStringLiteral("using <PASSWORD>")));
        QVERIFY(restCli.contains(QStringLiteral("taken at 20261224010203")));
        QVERIFY(restCli.contains(QStringLiteral("into TESTDB")));

        Db2MoveCommandOptions mv;
        mv.database = QStringLiteral("PRODDB");
        mv.user = QStringLiteral("db2inst1");
        mv.action = QStringLiteral("export");
        mv.schemas = QStringList{QStringLiteral("APP")};
        mv.tables = QStringList{QStringLiteral("ORDERS")};
        const QString mvCli = buildDb2MoveCli(mv);
        QVERIFY(mvCli.contains(QStringLiteral("db2move PRODDB export")));
        QVERIFY(mvCli.contains(QStringLiteral("-sn APP")));
        QVERIFY(mvCli.contains(QStringLiteral("-tn ORDERS")));
        QVERIFY(mvCli.contains(QStringLiteral("-u db2inst1 -p <PASSWORD>")));

        Db2DataTransferOptions ex;
        ex.mode = QStringLiteral("EXPORT");
        ex.tabSchema = QStringLiteral("APP");
        ex.tabName = QStringLiteral("ORDERS");
        ex.filePath = QStringLiteral("/tmp/orders.ixf");
        ex.fileFormat = QStringLiteral("IXF");
        QVERIFY(buildDb2ExportLoadCli(ex).contains(
            QStringLiteral("EXPORT TO '/tmp/orders.ixf' OF IXF SELECT * FROM \"APP\".\"ORDERS\"")));

        Db2DataTransferOptions ld;
        ld.mode = QStringLiteral("LOAD");
        ld.tabSchema = QStringLiteral("APP");
        ld.tabName = QStringLiteral("ORDERS");
        ld.filePath = QStringLiteral("/tmp/orders.del");
        ld.fileFormat = QStringLiteral("DEL");
        ld.loadAction = QStringLiteral("REPLACE");
        ld.nonRecoverable = true;
        const QString ldCli = buildDb2ExportLoadCli(ld);
        QVERIFY(ldCli.contains(QStringLiteral("LOAD FROM '/tmp/orders.del' OF DEL")));
        QVERIFY(ldCli.contains(QStringLiteral("REPLACE INTO \"APP\".\"ORDERS\" NONRECOVERABLE")));

        Db2DataTransferOptions curOpts;
        curOpts.mode = QStringLiteral("LOAD");
        curOpts.tabSchema = QStringLiteral("TEST");
        curOpts.tabName = QStringLiteral("TAB2");
        curOpts.fileFormat = QStringLiteral("CURSOR");
        curOpts.cursorName = QStringLiteral("mycursor");
        curOpts.cursorSelectSql = QStringLiteral("SELECT * FROM TEST.TAB1 WHERE STATUS = 'OPEN'");
        curOpts.loadAction = QStringLiteral("INSERT");
        curOpts.nonRecoverable = true;
        const QString adminSql = buildDb2LoadFromCursorAdminCmdSql(curOpts);
        QCOMPARE(adminSql,
                 QStringLiteral("CALL SYSPROC.ADMIN_CMD('LOAD FROM (SELECT * FROM TEST.TAB1 WHERE STATUS = ''OPEN'') OF CURSOR INSERT INTO \"TEST\".\"TAB2\" NONRECOVERABLE');"));
        const QString curCli = buildDb2ExportLoadCli(curOpts);
        QCOMPARE(curCli,
                 QStringLiteral("db2 \"DECLARE mycursor CURSOR FOR SELECT * FROM TEST.TAB1 WHERE STATUS = 'OPEN'\"\n"
                                "db2 \"LOAD FROM mycursor OF CURSOR INSERT INTO \"TEST\".\"TAB2\" NONRECOVERABLE\""));

        Db2DataTransferOptions badCur = curOpts;
        badCur.cursorSelectSql = QStringLiteral("SELECT * FROM T; DROP TABLE T");
        QVERIFY_EXCEPTION_THROWN(buildDb2LoadFromCursorAdminCmdSql(badCur), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDb2ExportLoadCli(badCur), std::runtime_error);
        badCur = curOpts;
        badCur.mode = QStringLiteral("EXPORT");
        QVERIFY_EXCEPTION_THROWN(buildDb2ExportLoadCli(badCur), std::runtime_error);
        badCur = curOpts;
        badCur.cursorName = QStringLiteral("bad-name!");
        QVERIFY_EXCEPTION_THROWN(buildDb2ExportLoadCli(badCur), std::runtime_error);

        QCOMPARE(redactDb2PasswordArgs(QStringLiteral("db2 backup db TEST user admin using s3cr3t online")),
                 QStringLiteral("db2 backup db TEST user admin using <PASSWORD> online"));
        QCOMPARE(redactDb2PasswordArgs(QStringLiteral("db2move TEST export -u admin -p mypass")),
                 QStringLiteral("db2move TEST export -u admin -p <PASSWORD>"));
    }

    void queryResultParsers() {
        // Tablespaces (MON_GET fallback math)
        QueryResult tbspRes;
        tbspRes.columns = QStringList{
            QStringLiteral("TBSP_NAME"), QStringLiteral("TBSP_ID"), QStringLiteral("TBSP_TYPE"),
            QStringLiteral("TBSP_CONTENT_TYPE"), QStringLiteral("TBSP_STATE"),
            QStringLiteral("TBSP_PAGE_SIZE"), QStringLiteral("TBSP_TOTAL_PAGES"),
            QStringLiteral("TBSP_USED_PAGES"), QStringLiteral("TBSP_RECLAIMABLE_SPACE_ENABLED")};
        tbspRes.rows.append(QVector<QVariant>{
            QStringLiteral("USERSPACE1"), 2, QStringLiteral("DMS"), QStringLiteral("LARGE"),
            QStringLiteral("NORMAL"), qint64(4096), qint64(1000), qint64(750), 1});
        const auto tbsps = parseDb2Tablespaces(tbspRes);
        QCOMPARE(int(tbsps.size()), 1);
        QCOMPARE(tbsps.at(0).freePages, qint64(250));
        QCOMPARE(tbsps.at(0).utilizationPct, 75.0);
        QCOMPARE(tbsps.at(0).totalSizeKb, qint64(4000));
        QVERIFY(tbsps.at(0).reclaimableSpaceEnabled);

        // Bufferpools (computed hit ratio)
        QueryResult bpRes;
        bpRes.columns = QStringList{
            QStringLiteral("BP_NAME"), QStringLiteral("POOL_DATA_L_READS"),
            QStringLiteral("POOL_DATA_P_READS"), QStringLiteral("POOL_INDEX_L_READS"),
            QStringLiteral("POOL_INDEX_P_READS")};
        bpRes.rows.append(QVector<QVariant>{
            QStringLiteral("IBMDEFAULTBP"), qint64(1000), qint64(50), qint64(1000), qint64(10)});
        const auto bps = parseDb2Bufferpools(bpRes);
        QCOMPARE(int(bps.size()), 1);
        QCOMPARE(bps.at(0).dataHitRatioPct, 95.0);
        QCOMPARE(bps.at(0).indexHitRatioPct, 99.0);
        QCOMPARE(bps.at(0).overallHitRatioPct, 97.0);

        // Lock waits (MON_GET_APPL_LOCKWAIT)
        QueryResult lwRes;
        lwRes.columns = QStringList{
            QStringLiteral("REQ_APPLICATION_HANDLE"), QStringLiteral("HLD_APPLICATION_HANDLE"),
            QStringLiteral("LOCK_MODE"), QStringLiteral("LOCK_MODE_REQUESTED"),
            QStringLiteral("LOCK_OBJECT_TYPE"), QStringLiteral("LOCK_WAIT_ELAPSED_TIME"),
            QStringLiteral("TABSCHEMA"), QStringLiteral("TABNAME"),
            QStringLiteral("REQ_USERID"), QStringLiteral("HLD_USERID")};
        lwRes.rows.append(QVector<QVariant>{
            qint64(101), qint64(55), QStringLiteral("X"), QStringLiteral("S"),
            QStringLiteral("ROW"), qint64(4200), QStringLiteral("APP"), QStringLiteral("ORDERS"),
            QStringLiteral("USER1"), QStringLiteral("USER2")});
        const auto waits = parseDb2LockWaits(lwRes);
        QCOMPARE(int(waits.size()), 1);
        QCOMPARE(waits.at(0).agentId, qint64(101));
        QCOMPARE(waits.at(0).agentIdHoldingLk, qint64(55));
        QCOMPARE(waits.at(0).lockWaitElapsedMs, qint64(4200));

        // Connections
        QueryResult connRes;
        connRes.columns = QStringList{
            QStringLiteral("APPLICATION_HANDLE"), QStringLiteral("APPLICATION_NAME"),
            QStringLiteral("SESSION_AUTH_ID"), QStringLiteral("CLIENT_WRKSTNNAME"),
            QStringLiteral("CLIENT_PID"), QStringLiteral("ROWS_READ"),
            QStringLiteral("ROWS_RETURNED"), QStringLiteral("TOTAL_CPU_TIME")};
        connRes.rows.append(QVector<QVariant>{
            qint64(55), QStringLiteral("java"), QStringLiteral("DB2INST1"),
            QStringLiteral("app-01"), qint64(4321), qint64(9000), qint64(100), qint64(50000)});
        const auto conns = parseDb2Connections(connRes);
        QCOMPARE(int(conns.size()), 1);
        QCOMPARE(conns.at(0).applicationHandle, qint64(55));
        QCOMPARE(conns.at(0).clientHost, QStringLiteral("app-01"));

        // Table maintenance
        QueryResult maintRes;
        maintRes.columns = QStringList{
            QStringLiteral("TABSCHEMA"), QStringLiteral("TABNAME"), QStringLiteral("CARD"),
            QStringLiteral("NPAGES"), QStringLiteral("FPAGES"), QStringLiteral("OVERFLOW"),
            QStringLiteral("STATS_TIME")};
        maintRes.rows.append(QVector<QVariant>{
            QStringLiteral("APP"), QStringLiteral("ORDERS"), qint64(1000),
            qint64(80), qint64(90), qint64(120), QString{}});
        const auto maint = parseDb2TableMaintenance(maintRes, 7, 5.0);
        QCOMPARE(int(maint.size()), 1);
        QCOMPARE(maint.at(0).overflowRatioPct, 12.0);
        QVERIFY(maint.at(0).needsRunstats);
        QVERIFY(maint.at(0).needsReorg);

        // Backup history
        QueryResult histRes;
        histRes.columns = QStringList{
            QStringLiteral("START_TIME"), QStringLiteral("END_TIME"), QStringLiteral("OPERATION"),
            QStringLiteral("OPERATIONTYPE"), QStringLiteral("OBJECTTYPE"), QStringLiteral("LOCATION"),
            QStringLiteral("DEVICETYPE"), QStringLiteral("SQLCODE")};
        histRes.rows.append(QVector<QVariant>{
            QStringLiteral("20261224010000"), QStringLiteral("20261224010500"),
            QStringLiteral("B"), QStringLiteral("N"), QStringLiteral("D"),
            QStringLiteral("/db2backup"), QStringLiteral("D"), 0});
        const auto hist = parseDb2BackupHistory(histRes);
        QCOMPARE(int(hist.size()), 1);
        QCOMPARE(hist.at(0).operation, QStringLiteral("B"));
        QCOMPARE(hist.at(0).location, QStringLiteral("/db2backup"));
    }

    void dialogPagesPreviewsSecurityAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test Db2");
        profile.driver = DatabaseKind::Db2;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 50000;
        profile.database = QStringLiteral("SAMPLE");
        profile.user = QStringLiteral("db2inst1");
        profile.password = QStringLiteral("SUPER_SECRET_DO_NOT_LEAK");

        QPointer<ui::Db2ToolsDialog> dlg(new ui::Db2ToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("db2Sidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("db2Pages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("db2Console"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0: ALTER TABLESPACE preview
        dlg->switchToPage(0);
        dlg->setAlterTablespaceValues(QStringLiteral("USERSPACE1"), Db2TablespaceResizeAction::Extend, 256, QStringLiteral("M"));
        auto *alterBtn = dlg->findChild<QPushButton *>(QStringLiteral("db2PreviewAlterTbspBtn"));
        QVERIFY(alterBtn != nullptr);
        alterBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("ALTER TABLESPACE \"USERSPACE1\" EXTEND (ALL 256 M);")));

        // Page 1: FORCE APPLICATION preview
        dlg->switchToPage(1);
        dlg->setForceHandleValue(4321);
        auto *forceBtn = dlg->findChild<QPushButton *>(QStringLiteral("db2PreviewForceBtn"));
        QVERIFY(forceBtn != nullptr);
        forceBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("FORCE APPLICATION (4321)")));

        // Page 2: RUNSTATS & REORG preview
        dlg->switchToPage(2);
        dlg->setMaintenanceTargetValues(QStringLiteral("APP"), QStringLiteral("ORDERS"));
        auto *rsBtn = dlg->findChild<QPushButton *>(QStringLiteral("db2PreviewRunstatsBtn"));
        auto *roBtn = dlg->findChild<QPushButton *>(QStringLiteral("db2PreviewReorgBtn"));
        QVERIFY(rsBtn != nullptr);
        QVERIFY(roBtn != nullptr);
        rsBtn->click();
        roBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("RUNSTATS ON TABLE \"APP\".\"ORDERS\"")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("REORG TABLE \"APP\".\"ORDERS\" INPLACE")));

        // Page 3: Redacted CLI previews (must never leak password!)
        dlg->switchToPage(3);
        dlg->setBackupWizardValues(QStringLiteral("/db2backup"), QStringLiteral("20261224010000"));
        dlg->setTransferWizardValues(QStringLiteral("EXPORT"), QStringLiteral("APP"), QStringLiteral("ORDERS"), QStringLiteral("/tmp/o.del"));
        auto *bakBtn = dlg->findChild<QPushButton *>(QStringLiteral("db2PreviewBackupCliBtn"));
        auto *restBtn = dlg->findChild<QPushButton *>(QStringLiteral("db2PreviewRestoreCliBtn"));
        auto *txBtn = dlg->findChild<QPushButton *>(QStringLiteral("db2PreviewTransferCliBtn"));
        QVERIFY(bakBtn != nullptr);
        QVERIFY(restBtn != nullptr);
        QVERIFY(txBtn != nullptr);
        bakBtn->click();
        restBtn->click();
        txBtn->click();
        const QString out = console->toPlainText();
        QVERIFY(out.contains(QStringLiteral("db2 backup db SAMPLE user db2inst1 using <PASSWORD>")));
        QVERIFY(out.contains(QStringLiteral("db2 restore db SAMPLE user db2inst1 using <PASSWORD>")));
        QVERIFY(out.contains(QStringLiteral("EXPORT TO '/tmp/o.del' OF DEL")));
        QVERIFY(!out.contains(QStringLiteral("SUPER_SECRET_DO_NOT_LEAK")));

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

QTEST_MAIN(Db2DbaTest)
#include "db2_dba_test.moc"
