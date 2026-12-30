// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cn_pg_ext_tools_dialog.hpp"
#include "quesail/cn_pg_ext_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class CnPgExtDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineClassificationAndCapabilities() {
        const DatabaseKind allEngines[] = {
            DatabaseKind::HighGo,
            DatabaseKind::Vastbase,
            DatabaseKind::UxDb,
            DatabaseKind::IvorySql,
            DatabaseKind::Cloudberry,
            DatabaseKind::OpenTenBase,
            DatabaseKind::Doltgres
        };
        for (DatabaseKind kind : allEngines) {
            QVERIFY(isCnPgExtDbaEngine(kind));
            QVERIFY(!CnPgExtDbaEngineDisplayName(kind).isEmpty());
            QVERIFY(!CnPgExtDbaEngineFamily(kind).isEmpty());
            QVERIFY(!CnPgExtDbaCompatFallbackNote(kind).isEmpty());
        }
        QVERIFY(!isCnPgExtDbaEngine(DatabaseKind::PostgreSQL));
        QVERIFY(!isCnPgExtDbaEngine(DatabaseKind::MySQL));

        QCOMPARE(CnPgExtDbaDumpBinaryName(DatabaseKind::Vastbase), QStringLiteral("gs_dump"));
        QCOMPARE(CnPgExtDbaDumpBinaryName(DatabaseKind::Cloudberry), QStringLiteral("gpbackup"));
        QCOMPARE(CnPgExtDbaDumpBinaryName(DatabaseKind::HighGo), QStringLiteral("pg_dump"));
        QCOMPARE(CnPgExtDbaBaseBackupBinaryName(DatabaseKind::Vastbase), QStringLiteral("gs_basebackup"));
        QCOMPARE(CnPgExtDbaBaseBackupBinaryName(DatabaseKind::IvorySql), QStringLiteral("pg_basebackup"));
        QCOMPARE(CnPgExtDbaCliClientBinaryName(DatabaseKind::Vastbase), QStringLiteral("vsql"));
        QCOMPARE(CnPgExtDbaCliClientBinaryName(DatabaseKind::UxDb), QStringLiteral("psql"));

        const auto vbCaps = CnPgExtDbaCapabilities(DatabaseKind::Vastbase);
        QVERIFY(vbCaps.isOpenGaussBased);
        QVERIFY(vbCaps.hasWalSendersFunc);
        QVERIFY(vbCaps.hasCompatMode);

        const auto cbCaps = CnPgExtDbaCapabilities(DatabaseKind::Cloudberry);
        QVERIFY(cbCaps.hasTopologyView);
        QVERIFY(cbCaps.hasDistributionSkew);

        const auto dgCaps = CnPgExtDbaCapabilities(DatabaseKind::Doltgres);
        QVERIFY(dgCaps.hasDoltVersionControl);
        QVERIFY(!dgCaps.hasReplicationSlots);
        QVERIFY(!dgCaps.hasPreparedXacts);
    }

    void quotingAndRedactionSafety() {
        QCOMPARE(CnPgExtDbaQuoteIdent(QStringLiteral("my\"table")), QStringLiteral("\"my\"\"table\""));
        QCOMPARE(CnPgExtDbaQuoteLiteral(QStringLiteral("it's ok")), QStringLiteral("'it''s ok'"));
        QCOMPARE(CnPgExtDbaShellQuote(QStringLiteral("/backup/a'b.dmp")), QStringLiteral("'/backup/a'\\''b.dmp'"));
        QVERIFY_EXCEPTION_THROWN(CnPgExtDbaQuoteIdent(QString()), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(CnPgExtDbaQuoteIdent(QStringLiteral("bad\nname")), std::runtime_error);

        const QString uri = QStringLiteral("postgres://admin:S3cr3t!@10.0.0.1:5432/appdb");
        const QString redactedUri = CnPgExtDbaRedactText(uri);
        QVERIFY(!redactedUri.contains(QStringLiteral("S3cr3t!")));
        QVERIFY(redactedUri.contains(QStringLiteral("<PASSWORD>")));
        // Idempotent on placeholders
        QCOMPARE(CnPgExtDbaRedactText(redactedUri), redactedUri);

        const QString cmd = QStringLiteral("PGPASSWORD=TopSecretValue pg_dump -h 127.0.0.1 -p 5432 -U ops --password=OtherSecret db");
        const QString redactedCmd = CnPgExtDbaRedactText(cmd);
        QVERIFY(!redactedCmd.contains(QStringLiteral("TopSecretValue")));
        QVERIFY(!redactedCmd.contains(QStringLiteral("OtherSecret")));
        QVERIFY(redactedCmd.contains(QStringLiteral("-p 5432")));
        QVERIFY(redactedCmd.contains(QStringLiteral("PGPASSWORD=<PASSWORD>")));
        QVERIFY(redactedCmd.contains(QStringLiteral("--password=<PASSWORD>")));
    }

    void clusterReplicationAndCompatSqlBuilders() {
        QVERIFY(CnPgExtDbaBuildCompatModeSql(DatabaseKind::IvorySql).contains(QStringLiteral("ivorysql.compatible_mode")));
        QVERIFY(CnPgExtDbaBuildCompatModeSql(DatabaseKind::Vastbase).contains(QStringLiteral("sql_compatibility")));
        QVERIFY(CnPgExtDbaBuildCompatModeSql(DatabaseKind::Doltgres).contains(QStringLiteral("active_branch()")));

        QVERIFY(CnPgExtDbaBuildClusterNodesSql(DatabaseKind::Cloudberry).contains(QStringLiteral("gp_segment_configuration")));
        QVERIFY(CnPgExtDbaBuildClusterNodesSql(DatabaseKind::OpenTenBase).contains(QStringLiteral("pgxc_node")));
        QVERIFY(CnPgExtDbaBuildClusterNodesSql(DatabaseKind::Doltgres).contains(QStringLiteral("dolt_branches")));
        QVERIFY(CnPgExtDbaBuildClusterNodesSql(DatabaseKind::Vastbase).contains(QStringLiteral("pg_stat_get_wal_senders()")));

        QVERIFY(CnPgExtDbaBuildReplicationSql(DatabaseKind::Vastbase).contains(QStringLiteral("pg_stat_get_wal_senders()")));
        QVERIFY(CnPgExtDbaBuildReplicationSql(DatabaseKind::HighGo).contains(QStringLiteral("pg_stat_replication")));
        QVERIFY(CnPgExtDbaBuildReplicationSql(DatabaseKind::Doltgres).contains(QStringLiteral("UNSUPPORTED")));
        QVERIFY(CnPgExtDbaBuildReplicationSlotsSql(DatabaseKind::UxDb).contains(QStringLiteral("pg_replication_slots")));
        QVERIFY(CnPgExtDbaBuildReplicationSlotsSql(DatabaseKind::Doltgres).contains(QStringLiteral("UNSUPPORTED")));
        QVERIFY(CnPgExtDbaBuildDoltStatusSql(50).contains(QStringLiteral("dolt_status")));
        QVERIFY(CnPgExtDbaBuildDoltLogSql(20).contains(QStringLiteral("dolt_log")));

        QueryResult nodeRes;
        nodeRes.columns = QStringList{
            QStringLiteral("node_id"), QStringLiteral("role"), QStringLiteral("content"),
            QStringLiteral("status"), QStringLiteral("hostname"), QStringLiteral("port"),
            QStringLiteral("address"), QStringLiteral("details")
        };
        nodeRes.rows.append(QVector<QVariant>{
            QStringLiteral("2"), QStringLiteral("primary"), QStringLiteral("0"),
            QStringLiteral("up"), QStringLiteral("seg01"), 6000,
            QStringLiteral("10.0.0.10"), QStringLiteral("segment")
        });
        const auto parsedNodes = CnPgExtDbaParseClusterNodes(nodeRes, DatabaseKind::Cloudberry);
        QCOMPARE(int(parsedNodes.size()), 1);
        QCOMPARE(parsedNodes.at(0).hostname, QStringLiteral("seg01"));
        QCOMPARE(parsedNodes.at(0).port, 6000);
    }

    void skewBloatAndDoltBranchSqlBuilders() {
        QVERIFY(CnPgExtDbaBuildTablespacesSql(DatabaseKind::HighGo).contains(QStringLiteral("pg_tablespace")));
        QVERIFY(CnPgExtDbaBuildDatabaseSizesSql(DatabaseKind::UxDb).contains(QStringLiteral("pg_database_size")));

        const QString cbTableSkew = CnPgExtDbaBuildDistributionSkewSql(
            DatabaseKind::Cloudberry, QStringLiteral("public"), QStringLiteral("orders"));
        QVERIFY(cbTableSkew.contains(QStringLiteral("gp_segment_id")));
        QVERIFY(cbTableSkew.contains(QStringLiteral("\"public\".\"orders\"")));

        const QString cbCatalogSkew = CnPgExtDbaBuildDistributionSkewSql(DatabaseKind::Cloudberry);
        QVERIFY(cbCatalogSkew.contains(QStringLiteral("gp_toolkit.gp_skew_coefficients")));

        const QString otbTableSkew = CnPgExtDbaBuildDistributionSkewSql(
            DatabaseKind::OpenTenBase, QStringLiteral("dw"), QStringLiteral("events"));
        QVERIFY(otbTableSkew.contains(QStringLiteral("xc_node_id")));
        QVERIFY(CnPgExtDbaBuildDistributionSkewSql(DatabaseKind::OpenTenBase).contains(QStringLiteral("pgxc_class")));

        const QString bloatSql = CnPgExtDbaBuildBloatCheckSql(DatabaseKind::IvorySql, 500, QStringLiteral("app"), 30);
        QVERIFY(bloatSql.contains(QStringLiteral("n_dead_tup >= 500")));
        QVERIFY(bloatSql.contains(QStringLiteral("schemaname = 'app'")));
        QVERIFY(bloatSql.contains(QStringLiteral("LIMIT 30")));

        QCOMPARE(CnPgExtDbaBuildDoltBranchSql(CnPgExtDbaDoltAction::BranchCreate, QStringLiteral("dev"), QStringLiteral("main")),
                 QStringLiteral("SELECT dolt_branch('dev', 'main');"));
        QCOMPARE(CnPgExtDbaBuildDoltBranchSql(CnPgExtDbaDoltAction::BranchCheckout, QStringLiteral("dev")),
                 QStringLiteral("SELECT dolt_checkout('dev');"));
        QCOMPARE(CnPgExtDbaBuildDoltBranchSql(CnPgExtDbaDoltAction::BranchMerge, QStringLiteral("dev")),
                 QStringLiteral("SELECT dolt_merge('dev');"));
        QCOMPARE(CnPgExtDbaBuildDoltBranchSql(CnPgExtDbaDoltAction::DiffSummary, QStringLiteral("dev"), QStringLiteral("main")),
                 QStringLiteral("SELECT * FROM dolt_diff_summary('main', 'dev');"));
        QCOMPARE(CnPgExtDbaBuildDoltBranchSql(CnPgExtDbaDoltAction::CommitAll, {}, {}, QStringLiteral("msg'1")),
                 QStringLiteral("CALL dolt_commit('-Am', 'msg''1');"));
        QVERIFY_EXCEPTION_THROWN(CnPgExtDbaBuildDoltBranchSql(CnPgExtDbaDoltAction::BranchCreate, QString()), std::runtime_error);
    }

    void sessionsLocksMaintenanceAndBackupBuilders() {
        QVERIFY(CnPgExtDbaBuildSessionsSql(DatabaseKind::HighGo, true, 40).contains(QStringLiteral("state <> 'idle'")));
        const QString vbSess = CnPgExtDbaBuildSessionsSql(DatabaseKind::Vastbase, true, 40);
        QVERIFY(vbSess.contains(QStringLiteral("CASE WHEN waiting THEN 'Lock' ELSE '' END AS wait_event_type")));
        QVERIFY(!vbSess.contains(QStringLiteral("COALESCE(wait_event_type")));
        QVERIFY(CnPgExtDbaBuildLockWaitsSql(DatabaseKind::IvorySql).contains(QStringLiteral("pg_blocking_pids")));
        const QString vbLocks = CnPgExtDbaBuildLockWaitsSql(DatabaseKind::Vastbase);
        QVERIFY(vbLocks.contains(QStringLiteral("JOIN pg_locks kl")));
        QVERIFY(vbLocks.contains(QStringLiteral("CASE WHEN ba.waiting THEN 'Lock'")));
        QVERIFY(!vbLocks.contains(QStringLiteral("ba.wait_event_type")));
        QVERIFY(CnPgExtDbaBuildPreparedXactsSql(DatabaseKind::OpenTenBase).contains(QStringLiteral("pg_prepared_xacts")));
        QVERIFY(CnPgExtDbaBuildPreparedXactsSql(DatabaseKind::Doltgres).contains(QStringLiteral("UNSUPPORTED")));

        QCOMPARE(CnPgExtDbaBuildCancelBackendSql(123), QStringLiteral("SELECT pg_cancel_backend(123);"));
        QCOMPARE(CnPgExtDbaBuildTerminateBackendSql(456), QStringLiteral("SELECT pg_terminate_backend(456);"));
        QVERIFY_EXCEPTION_THROWN(CnPgExtDbaBuildCancelBackendSql(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(CnPgExtDbaBuildTerminateBackendSql(-2), std::runtime_error);

        QCOMPARE(CnPgExtDbaBuildMaintenanceSql(DatabaseKind::HighGo, CnPgExtDbaMaintenanceAction::VacuumAnalyzeVerbose, QStringLiteral("public"), QStringLiteral("t1")),
                 QStringLiteral("VACUUM (ANALYZE, VERBOSE) \"public\".\"t1\";"));
        QCOMPARE(CnPgExtDbaBuildMaintenanceSql(DatabaseKind::UxDb, CnPgExtDbaMaintenanceAction::Checkpoint),
                 QStringLiteral("CHECKPOINT;"));
        QCOMPARE(CnPgExtDbaBuildMaintenanceSql(DatabaseKind::IvorySql, CnPgExtDbaMaintenanceAction::ResetStatStatements),
                 QStringLiteral("SELECT pg_stat_statements_reset();"));
        QCOMPARE(CnPgExtDbaBuildMaintenanceSql(DatabaseKind::Doltgres, CnPgExtDbaMaintenanceAction::DoltCommit, {}, {}, QStringLiteral("snap")),
                 QStringLiteral("CALL dolt_commit('-Am', 'snap');"));
        QVERIFY_EXCEPTION_THROWN(
            CnPgExtDbaBuildMaintenanceSql(DatabaseKind::HighGo, CnPgExtDbaMaintenanceAction::DoltCommit),
            std::runtime_error);

        // Parameter health parser check
        QueryResult pRes;
        pRes.columns = QStringList{QStringLiteral("name"), QStringLiteral("setting"), QStringLiteral("unit"), QStringLiteral("source"), QStringLiteral("category")};
        pRes.rows.append(QVector<QVariant>{QStringLiteral("autovacuum"), QStringLiteral("off"), QString(), QStringLiteral("override"), QStringLiteral("Autovacuum")});
        pRes.rows.append(QVector<QVariant>{QStringLiteral("ivorysql.compatible_mode"), QStringLiteral("oracle"), QString(), QStringLiteral("default"), QStringLiteral("Compatibility")});
        const auto params = CnPgExtDbaParseParams(pRes, DatabaseKind::IvorySql);
        QCOMPARE(int(params.size()), 2);
        QCOMPARE(params.at(0).healthLevel, QStringLiteral("warning"));
        QCOMPARE(params.at(1).healthLevel, QStringLiteral("info"));

        // Backup CLI wizard across engines
        CnPgExtDbaBackupOptions vbOpt;
        vbOpt.kind = DatabaseKind::Vastbase;
        vbOpt.host = QStringLiteral("10.0.0.2");
        vbOpt.port = 5432;
        vbOpt.user = QStringLiteral("vbadmin");
        vbOpt.database = QStringLiteral("prod");
        vbOpt.outputPath = QStringLiteral("/bak/prod.dmp");
        const QString vbCmd = CnPgExtDbaBuildBackupCommand(vbOpt);
        QVERIFY(vbCmd.contains(QStringLiteral("gs_dump")));
        QVERIFY(vbCmd.contains(QStringLiteral("-p 5432")));
        QVERIFY(vbCmd.contains(QStringLiteral("-W")));
        QVERIFY(vbCmd.contains(QStringLiteral("<PASSWORD>")));

        CnPgExtDbaBackupOptions cbOpt = vbOpt;
        cbOpt.kind = DatabaseKind::Cloudberry;
        cbOpt.outputPath = QStringLiteral("/bak/gpdir");
        cbOpt.jobs = 4;
        const QString cbCmd = CnPgExtDbaBuildBackupCommand(cbOpt);
        QVERIFY(cbCmd.contains(QStringLiteral("gpbackup")));
        QVERIFY(cbCmd.contains(QStringLiteral("--backup-dir")));
        QVERIFY(cbCmd.contains(QStringLiteral("--jobs 4")));

        CnPgExtDbaBackupOptions baseOpt = vbOpt;
        baseOpt.kind = DatabaseKind::HighGo;
        baseOpt.tool = CnPgExtDbaBackupTool::PgBaseBackup;
        baseOpt.format = CnPgExtDbaDumpFormat::Tar;
        const QString baseCmd = CnPgExtDbaBuildBackupCommand(baseOpt);
        QVERIFY(baseCmd.contains(QStringLiteral("pg_basebackup")));
        QVERIFY(baseCmd.contains(QStringLiteral("-Ft -z")));
    }

    void dialogSmokeThemesAndHygiene() {
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"), QStringLiteral("dark"),
            QStringLiteral("light-yellow"), QStringLiteral("light-green")
        };

        ConnectionProfile cb;
        cb.name = QStringLiteral("cb-prod");
        cb.driver = DatabaseKind::Cloudberry;
        cb.host = QStringLiteral("127.0.0.1");
        cb.port = 5432;
        cb.user = QStringLiteral("gpadmin");
        cb.database = QStringLiteral("warehouse");
        cb.password = QStringLiteral("DoNotLeakThisPassword!");

        QPointer<ui::CnPgExtToolsDialog> dlg(new ui::CnPgExtToolsDialog(cb));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->headerTitleText().contains(QStringLiteral("Cloudberry")));
        QCOMPARE(dlg->headerEngineBadgeText(), QStringLiteral("Cloudberry"));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("cnPgExtSidebar"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(sidebar->width() >= 212);

        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("cnPgExtPages"));
        QVERIFY(pages != nullptr);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            dlg->switchToPage(i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        dlg->previewOverviewSql();
        dlg->previewClusterNodesSql();
        dlg->previewBackupCommand();
        const QString console = dlg->consoleText();
        QVERIFY(console.contains(QStringLiteral("gp_segment_configuration")));
        QVERIFY(console.contains(QStringLiteral("gpbackup")));
        QVERIFY(!console.contains(cb.password));

        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            ui::notifyThemeRefreshes();
            dlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();

        auto *plain = dlg->findChild<QPlainTextEdit *>(QStringLiteral("cnPgExtConsole"));
        QVERIFY(plain != nullptr);
        QVERIFY(plain->isReadOnly());

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dlg.isNull());
    }
};

QTEST_MAIN(CnPgExtDbaTest)
#include "cn_pg_ext_dba_test.moc"
