// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sqlserver_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "sqlserver_tools_dialog.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QPointer>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class SqlServerDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void backupAndRestoreSqlBuilders() {
        SqlServerBackupOptions opt;
        opt.database = QStringLiteral("Sales]Db");
        opt.backupPath = QStringLiteral("/var/opt/mssql/backup/it's_sales.bak");
        opt.type = SqlServerBackupType::Full;
        opt.copyOnly = true;
        opt.compression = true;
        opt.checksum = true;
        opt.init = true;
        opt.statsPercent = 5;
        opt.description = QStringLiteral("Nightly 'full' backup");

        const QString fullSql = buildSqlServerBackupSql(opt);
        QVERIFY(fullSql.contains(QStringLiteral("BACKUP DATABASE [Sales]]Db]")));
        QVERIFY(fullSql.contains(QStringLiteral("N'/var/opt/mssql/backup/it''s_sales.bak'")));
        QVERIFY(fullSql.contains(QStringLiteral("COPY_ONLY")));
        QVERIFY(fullSql.contains(QStringLiteral("INIT")));
        QVERIFY(fullSql.contains(QStringLiteral("COMPRESSION")));
        QVERIFY(fullSql.contains(QStringLiteral("CHECKSUM")));
        QVERIFY(fullSql.contains(QStringLiteral("STATS = 5")));
        QVERIFY(fullSql.contains(QStringLiteral("DESCRIPTION = N'Nightly ''full'' backup'")));

        opt.type = SqlServerBackupType::Differential;
        opt.init = false;
        opt.compression = false;
        const QString diffSql = buildSqlServerBackupSql(opt);
        QVERIFY(diffSql.contains(QStringLiteral("BACKUP DATABASE")));
        QVERIFY(diffSql.contains(QStringLiteral("DIFFERENTIAL")));
        QVERIFY(diffSql.contains(QStringLiteral("NOINIT")));
        QVERIFY(!diffSql.contains(QStringLiteral("COMPRESSION")));

        opt.type = SqlServerBackupType::TransactionLog;
        const QString logSql = buildSqlServerBackupSql(opt);
        QVERIFY(logSql.contains(QStringLiteral("BACKUP LOG")));

        const QString headerSql = buildSqlServerRestoreHeaderOnlySql(QStringLiteral("D:\\bak\\a.bak"));
        QVERIFY(headerSql.contains(QStringLiteral("RESTORE HEADERONLY FROM DISK = N'D:\\bak\\a.bak'")));

        const QString fileListSql = buildSqlServerRestoreFileListOnlySql(QStringLiteral("D:\\bak\\a.bak"));
        QVERIFY(fileListSql.contains(QStringLiteral("RESTORE FILELISTONLY FROM DISK = N'D:\\bak\\a.bak'")));

        SqlServerRestoreOptions rOpt;
        rOpt.database = QStringLiteral("SalesRestore");
        rOpt.backupPath = QStringLiteral("/var/opt/mssql/backup/sales.bak");
        rOpt.moves.append(SqlServerRestoreMove{QStringLiteral("SalesDb"), QStringLiteral("/data/sales.mdf")});
        rOpt.moves.append(SqlServerRestoreMove{QStringLiteral("SalesDb_log"), QStringLiteral("/data/sales_log.ldf")});
        rOpt.replace = true;
        rOpt.recovery = true;
        rOpt.singleUser = true;
        rOpt.statsPercent = 10;

        const QString restoreSql = buildSqlServerRestoreSql(rOpt);
        QVERIFY(restoreSql.contains(QStringLiteral("SET SINGLE_USER WITH ROLLBACK IMMEDIATE")));
        QVERIFY(restoreSql.contains(QStringLiteral("RESTORE DATABASE [SalesRestore]")));
        QVERIFY(restoreSql.contains(QStringLiteral("MOVE N'SalesDb' TO N'/data/sales.mdf'")));
        QVERIFY(restoreSql.contains(QStringLiteral("MOVE N'SalesDb_log' TO N'/data/sales_log.ldf'")));
        QVERIFY(restoreSql.contains(QStringLiteral("REPLACE")));
        QVERIFY(restoreSql.contains(QStringLiteral("RECOVERY")));
        QVERIFY(restoreSql.contains(QStringLiteral("SET MULTI_USER")));

        rOpt.recovery = false;
        rOpt.singleUser = false;
        const QString norecSql = buildSqlServerRestoreSql(rOpt);
        QVERIFY(norecSql.contains(QStringLiteral("NORECOVERY")));
        QVERIFY(!norecSql.contains(QStringLiteral("SINGLE_USER")));
    }

    void queryStoreLinkedPropsAndIndexSqlBuilders() {
        QVERIFY(buildSqlServerQueryStoreStatusSql().contains(QStringLiteral("sys.database_query_store_options")));

        const QString qsCpu = buildSqlServerQueryStoreTopSql(999, QStringLiteral("cpu"));
        QVERIFY(qsCpu.contains(QStringLiteral("TOP (500)")));
        QVERIFY(qsCpu.contains(QStringLiteral("ORDER BY avg_cpu_ms DESC")));

        const QString qsReads = buildSqlServerQueryStoreTopSql(0, QStringLiteral("reads"));
        QVERIFY(qsReads.contains(QStringLiteral("TOP (1)")));
        QVERIFY(qsReads.contains(QStringLiteral("ORDER BY avg_logical_reads DESC")));

        const QString qsExec = buildSqlServerQueryStoreTopSql(25, QStringLiteral("executions"));
        QVERIFY(qsExec.contains(QStringLiteral("TOP (25)")));
        QVERIFY(qsExec.contains(QStringLiteral("ORDER BY count_executions DESC")));

        QCOMPARE(buildSqlServerForcePlanSql(12, 34, true),
                 QStringLiteral("EXEC sp_query_store_force_plan @query_id = 12, @plan_id = 34;"));
        QCOMPARE(buildSqlServerForcePlanSql(12, 34, false),
                 QStringLiteral("EXEC sp_query_store_unforce_plan @query_id = 12, @plan_id = 34;"));

        const QString createLs = buildSqlServerCreateLinkedServerSql(
            QStringLiteral("REMOTE_ERP"), QStringLiteral("SQL Server"),
            QStringLiteral("MSOLEDBSQL"), QStringLiteral("erp.internal,1433"));
        QVERIFY(createLs.contains(QStringLiteral("sp_addlinkedserver")));
        QVERIFY(createLs.contains(QStringLiteral("N'REMOTE_ERP'")));
        QVERIFY(!createLs.contains(QStringLiteral("@rmtpassword")));

        const QString dropLs = buildSqlServerDropLinkedServerSql(QStringLiteral("REMOTE_ERP"), true);
        QVERIFY(dropLs.contains(QStringLiteral("sp_dropserver")));
        QVERIFY(dropLs.contains(QStringLiteral("@droplogins = 'droplogins'")));

        const QString dropLsNoLogins = buildSqlServerDropLinkedServerSql(QStringLiteral("REMOTE_ERP"), false);
        QVERIFY(!dropLsNoLogins.contains(QStringLiteral("droplogins")));

        QCOMPARE(buildSqlServerTestLinkedServerSql(QStringLiteral("REMOTE_ERP")),
                 QStringLiteral("EXEC master.dbo.sp_testlinkedserver @servername = N'REMOTE_ERP';"));

        const QString epQuery = buildSqlServerExtendedPropertiesSql(QStringLiteral("dbo"), QStringLiteral("Orders"));
        QVERIFY(epQuery.contains(QStringLiteral("sys.extended_properties")));
        QVERIFY(epQuery.contains(QStringLiteral("o.name = N'Orders'")));

        const QString epAddCol = buildSqlServerUpsertExtendedPropertySql(
            QStringLiteral("dbo"), QStringLiteral("Orders"), QStringLiteral("Amount"),
            QStringLiteral("MS_Description"), QStringLiteral("Order's total"), false);
        QVERIFY(epAddCol.contains(QStringLiteral("sys.sp_addextendedproperty")));
        QVERIFY(epAddCol.contains(QStringLiteral("@level2type = N'COLUMN'")));
        QVERIFY(epAddCol.contains(QStringLiteral("N'Order''s total'")));

        const QString epUpdTable = buildSqlServerUpsertExtendedPropertySql(
            QStringLiteral("dbo"), QStringLiteral("Orders"), QString{},
            QStringLiteral("MS_Description"), QStringLiteral("Orders table"), true);
        QVERIFY(epUpdTable.contains(QStringLiteral("sys.sp_updateextendedproperty")));
        QVERIFY(!epUpdTable.contains(QStringLiteral("@level2type")));

        const QString epDrop = buildSqlServerDropExtendedPropertySql(
            QStringLiteral("dbo"), QStringLiteral("Orders"), QStringLiteral("Amount"),
            QStringLiteral("MS_Description"));
        QVERIFY(epDrop.contains(QStringLiteral("sys.sp_dropextendedproperty")));
        QVERIFY(epDrop.contains(QStringLiteral("@level2name = N'Amount'")));

        const QString fragSql = buildSqlServerIndexFragSql(15.5, 250);
        QVERIFY(fragSql.contains(QStringLiteral("sys.dm_db_index_physical_stats")));
        QVERIFY(fragSql.contains(QStringLiteral("15.50")));
        QVERIFY(fragSql.contains(QStringLiteral("250")));

        QCOMPARE(buildSqlServerIndexMaintainSql(QStringLiteral("dbo"), QStringLiteral("Orders"),
                                                QStringLiteral("IX_Date"), true, true),
                 QStringLiteral("ALTER INDEX [IX_Date] ON [dbo].[Orders] REBUILD WITH (ONLINE = ON);"));
        QCOMPARE(buildSqlServerIndexMaintainSql(QStringLiteral("dbo"), QStringLiteral("Orders"),
                                                QStringLiteral("IX_Date"), false, false),
                 QStringLiteral("ALTER INDEX [IX_Date] ON [dbo].[Orders] REORGANIZE;"));
        QCOMPARE(buildSqlServerUpdateStatisticsSql(QStringLiteral("dbo"), QStringLiteral("Orders"), true),
                 QStringLiteral("UPDATE STATISTICS [dbo].[Orders] WITH FULLSCAN;"));
        QCOMPARE(buildSqlServerUpdateStatisticsSql(QStringLiteral("dbo"), QStringLiteral("Orders"), false),
                 QStringLiteral("UPDATE STATISTICS [dbo].[Orders];"));
    }

    void invalidInputValidationThrows() {
        SqlServerBackupOptions badBackup;
        badBackup.database = QString{};
        badBackup.backupPath = QStringLiteral("/tmp/a.bak");
        QVERIFY_EXCEPTION_THROWN(buildSqlServerBackupSql(badBackup), std::runtime_error);

        badBackup.database = QStringLiteral("AppDb");
        badBackup.backupPath = QStringLiteral("/tmp/bad\npath.bak");
        QVERIFY_EXCEPTION_THROWN(buildSqlServerBackupSql(badBackup), std::runtime_error);

        badBackup.backupPath = QStringLiteral("/tmp/ok.bak");
        badBackup.statsPercent = 120;
        QVERIFY_EXCEPTION_THROWN(buildSqlServerBackupSql(badBackup), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildSqlServerRestoreHeaderOnlySql(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerRestoreFileListOnlySql(QStringLiteral("a\tb.bak")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerForcePlanSql(0, 5, true), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerForcePlanSql(5, -1, false), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerCreateLinkedServerSql(QString{}, QString{}, QStringLiteral("P"), QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerDropLinkedServerSql(QStringLiteral("  "), true), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerIndexMaintainSql(QStringLiteral("dbo"), QStringLiteral("t"), QString{}, true), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerUpdateStatisticsSql(QString{}, QStringLiteral("t"), false), std::runtime_error);
    }

    void resultParsers() {
        // Backup file list
        QueryResult bakRes;
        bakRes.columns = QStringList{QStringLiteral("LogicalName"), QStringLiteral("PhysicalName"),
                                     QStringLiteral("Type"), QStringLiteral("FileGroupName"),
                                     QStringLiteral("Size"), QStringLiteral("MaxSize")};
        bakRes.rows.append(QVector<QVariant>{QStringLiteral("AppDb"), QStringLiteral("/data/AppDb.mdf"),
                                             QStringLiteral("D"), QStringLiteral("PRIMARY"),
                                             qint64(10485760), qint64(104857600)});
        bakRes.rows.append(QVector<QVariant>{QStringLiteral("AppDb_log"), QStringLiteral("/data/AppDb.ldf"),
                                             QStringLiteral("L"), QString{},
                                             qint64(2097152), qint64(52428800)});
        const auto files = parseSqlServerBackupFileList(bakRes);
        QCOMPARE(int(files.size()), 2);
        QCOMPARE(files.at(0).logicalName, QStringLiteral("AppDb"));
        QCOMPARE(files.at(0).sizeBytes, qint64(10485760));
        QCOMPARE(files.at(1).type, QStringLiteral("L"));

        // Query Store rows
        QueryResult qsRes;
        qsRes.columns = QStringList{QStringLiteral("query_id"), QStringLiteral("plan_id"),
                                    QStringLiteral("sql_text"), QStringLiteral("count_executions"),
                                    QStringLiteral("avg_duration_ms"), QStringLiteral("avg_cpu_ms"),
                                    QStringLiteral("avg_logical_reads"), QStringLiteral("is_forced_plan"),
                                    QStringLiteral("has_regression")};
        qsRes.rows.append(QVector<QVariant>{qint64(101), qint64(202), QStringLiteral("SELECT * FROM dbo.Orders"),
                                            qint64(50), 12.5, 4.2, 320.0, true, false});
        const auto qsRows = parseSqlServerQueryStoreRows(qsRes);
        QCOMPARE(int(qsRows.size()), 1);
        QCOMPARE(qsRows.at(0).queryId, qint64(101));
        QCOMPARE(qsRows.at(0).planId, qint64(202));
        QVERIFY(qsRows.at(0).isForcedPlan);
        QVERIFY(!qsRows.at(0).hasRegression);

        // Linked servers
        QueryResult lsRes;
        lsRes.columns = QStringList{QStringLiteral("server_id"), QStringLiteral("name"),
                                    QStringLiteral("product"), QStringLiteral("provider"),
                                    QStringLiteral("data_source"), QStringLiteral("is_linked"),
                                    QStringLiteral("is_rpc_out_enabled"), QStringLiteral("is_data_access_enabled")};
        lsRes.rows.append(QVector<QVariant>{2, QStringLiteral("ERP"), QStringLiteral("SQL Server"),
                                            QStringLiteral("MSOLEDBSQL"), QStringLiteral("10.0.0.9"),
                                            1, 1, 0});
        const auto servers = parseSqlServerLinkedServers(lsRes);
        QCOMPARE(int(servers.size()), 1);
        QCOMPARE(servers.at(0).name, QStringLiteral("ERP"));
        QVERIFY(servers.at(0).isRpcOutEnabled);
        QVERIFY(!servers.at(0).isDataAccessEnabled);

        // Index fragmentation
        QueryResult fragRes;
        fragRes.columns = QStringList{QStringLiteral("schema_name"), QStringLiteral("table_name"),
                                      QStringLiteral("index_name"), QStringLiteral("index_type"),
                                      QStringLiteral("avg_fragmentation_percent"), QStringLiteral("page_count"),
                                      QStringLiteral("recommended_action")};
        fragRes.rows.append(QVector<QVariant>{QStringLiteral("dbo"), QStringLiteral("Orders"),
                                              QStringLiteral("IX_Customer"), QStringLiteral("NONCLUSTERED INDEX"),
                                              42.75, qint64(1200), QString{}});
        const auto fragRows = parseSqlServerIndexFragRows(fragRes);
        QCOMPARE(int(fragRows.size()), 1);
        QCOMPARE(fragRows.at(0).recommendedAction, QStringLiteral("REBUILD"));
        QCOMPARE(fragRows.at(0).pageCount, qint64(1200));
    }

    void deadlockXmlParsingAndErrors() {
        const QString xml = QStringLiteral(
            "<deadlock-list>"
            "  <deadlock>"
            "    <victim-list><victimProcess id=\"procA\"/></victim-list>"
            "    <process-list>"
            "      <process id=\"procA\" spid=\"52\" loginname=\"u1\" hostname=\"h1\" waitresource=\"KEY:1\" status=\"suspended\">"
            "        <inputbuf>UPDATE t1 SET x = 1</inputbuf>"
            "      </process>"
            "      <process id=\"procB\" spid=\"59\" loginname=\"u2\" hostname=\"h2\" waitresource=\"KEY:2\" status=\"suspended\">"
            "        <inputbuf>UPDATE t2 SET y = 2</inputbuf>"
            "      </process>"
            "    </process-list>"
            "    <resource-list>"
            "      <keylock objectname=\"db.dbo.t1\" indexname=\"PK_t1\" mode=\"X\">"
            "        <owner-list><owner id=\"procB\" mode=\"S\"/></owner-list>"
            "        <waiter-list><waiter id=\"procA\" mode=\"X\"/></waiter-list>"
            "      </keylock>"
            "      <keylock objectname=\"db.dbo.t2\" indexname=\"PK_t2\" mode=\"X\">"
            "        <owner-list><owner id=\"procA\" mode=\"S\"/></owner-list>"
            "        <waiter-list><waiter id=\"procB\" mode=\"X\"/></waiter-list>"
            "      </keylock>"
            "    </resource-list>"
            "  </deadlock>"
            "</deadlock-list>");

        const auto report = parseSqlServerDeadlockXml(xml);
        QVERIFY2(report.valid, qPrintable(report.error));
        QCOMPARE(report.victimId, QStringLiteral("procA"));
        QCOMPARE(int(report.processes.size()), 2);
        QVERIFY(report.processes.at(0).isVictim);
        QVERIFY(!report.processes.at(1).isVictim);
        QCOMPARE(report.processes.at(0).spid, QStringLiteral("52"));
        QVERIFY(report.processes.at(0).inputBuf.contains(QStringLiteral("UPDATE t1")));
        QCOMPARE(int(report.resources.size()), 2);
        QCOMPARE(report.resources.at(0).objectName, QStringLiteral("db.dbo.t1"));
        QVERIFY(report.resources.at(0).ownerIds.contains(QStringLiteral("procB")));
        QVERIFY(report.resources.at(0).waiterIds.contains(QStringLiteral("procA")));

        const auto badXml = parseSqlServerDeadlockXml(QStringLiteral("<deadlock><broken>"));
        QVERIFY(!badXml.valid);
        QVERIFY(!badXml.error.isEmpty());

        const auto emptyXml = parseSqlServerDeadlockXml(QStringLiteral("   "));
        QVERIFY(!emptyXml.valid);

        const auto wrongRoot = parseSqlServerDeadlockXml(QStringLiteral("<root><item/></root>"));
        QVERIFY(!wrongRoot.valid);
    }

    void dialogOffscreenLifecycleAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test SQL Server");
        profile.driver = DatabaseKind::SQLServer;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 1433;
        profile.database = QStringLiteral("AppDb");

        QPointer<ui::SqlServerToolsDialog> dlg(new ui::SqlServerToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        for (int i = 0; i < 4; ++i) {
            dlg->switchToPage(i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        dlg->switchToPage(0);
        dlg->previewBackupSql();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("BACKUP DATABASE [AppDb]")));

        dlg->switchToPage(3);
        const QString dlXml = QStringLiteral(
            "<deadlock><victim-list><victimProcess id=\"v1\"/></victim-list>"
            "<process-list>"
            "<process id=\"v1\" spid=\"70\" loginname=\"app\" hostname=\"web1\"><inputbuf>SELECT 1</inputbuf></process>"
            "<process id=\"p2\" spid=\"71\" loginname=\"job\" hostname=\"wrk1\"><inputbuf>UPDATE t SET a=1</inputbuf></process>"
            "</process-list>"
            "<resource-list>"
            "<pagelock objectname=\"AppDb.dbo.t\" mode=\"IX\"><owner-list><owner id=\"p2\" mode=\"X\"/></owner-list><waiter-list><waiter id=\"v1\" mode=\"S\"/></waiter-list></pagelock>"
            "</resource-list></deadlock>");
        dlg->analyzeDeadlockXml(dlXml);
        QCOMPARE(dlg->deadlockProcessRowCount(), 2);
        QCOMPARE(dlg->deadlockResourceRowCount(), 1);
        QVERIFY(dlg->deadlockVictimText().contains(QStringLiteral("v1")));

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

QTEST_MAIN(SqlServerDbaTest)
#include "sqlserver_dba_test.moc"
