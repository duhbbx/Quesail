// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cn_pg_tools_dialog.hpp"
#include "cn_pg_tools_pane.hpp"
#include "quesail/cn_pg_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QClipboard>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class CnPgDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineClassificationHelpers() {
        QVERIFY(isCnPgEngine(DatabaseKind::Kingbase));
        QVERIFY(isCnPgEngine(DatabaseKind::OpenGauss));
        QVERIFY(isCnPgEngine(DatabaseKind::GaussDb));
        QVERIFY(isCnPgEngine(DatabaseKind::MogDb));
        QVERIFY(!isCnPgEngine(DatabaseKind::PostgreSQL));

        QVERIFY(isKingbaseEngine(DatabaseKind::Kingbase));
        QVERIFY(!isKingbaseEngine(DatabaseKind::OpenGauss));
        QVERIFY(isGaussFamilyEngine(DatabaseKind::OpenGauss));
        QVERIFY(isGaussFamilyEngine(DatabaseKind::GaussDb));
        QVERIFY(isGaussFamilyEngine(DatabaseKind::MogDb));

        QCOMPARE(cnPgEngineDisplayName(DatabaseKind::Kingbase), QStringLiteral("KingbaseES"));
        QCOMPARE(cnPgEngineDisplayName(DatabaseKind::OpenGauss), QStringLiteral("openGauss"));
        QCOMPARE(cnPgEngineDisplayName(DatabaseKind::GaussDb), QStringLiteral("GaussDB"));
        QCOMPARE(cnPgEngineDisplayName(DatabaseKind::MogDb), QStringLiteral("MogDB"));

        QCOMPARE(cnPgCatalogPrefix(DatabaseKind::Kingbase), QStringLiteral("sys_"));
        QCOMPARE(cnPgCatalogPrefix(DatabaseKind::OpenGauss), QStringLiteral("pg_"));
        QCOMPARE(cnPgDumpBinaryName(DatabaseKind::Kingbase), QStringLiteral("sys_dump"));
        QCOMPARE(cnPgDumpBinaryName(DatabaseKind::GaussDb), QStringLiteral("gs_dump"));
        QCOMPARE(cnPgRestoreBinaryName(DatabaseKind::Kingbase), QStringLiteral("sys_restore"));
        QCOMPARE(cnPgRestoreBinaryName(DatabaseKind::MogDb), QStringLiteral("gs_restore"));
    }

    void compatibilityAndParamsSqlBuilders() {
        QCOMPARE(buildCnPgShowCompatibilitySql(DatabaseKind::Kingbase),
                 QStringLiteral("SHOW database_mode;"));
        QCOMPARE(buildCnPgShowCompatibilitySql(DatabaseKind::OpenGauss),
                 QStringLiteral("SHOW sql_compatibility;"));
        QCOMPARE(buildCnPgShowCompatibilitySql(DatabaseKind::GaussDb),
                 QStringLiteral("SHOW sql_compatibility;"));
        QCOMPARE(buildCnPgShowCompatibilitySql(DatabaseKind::MogDb),
                 QStringLiteral("SHOW sql_compatibility;"));

        const QString kbCompat = buildCnPgVersionAndModeSql(DatabaseKind::Kingbase);
        QVERIFY(kbCompat.contains(QStringLiteral("sys_database")));
        QVERIFY(kbCompat.contains(QStringLiteral("database_mode")));
        QVERIFY(kbCompat.contains(QStringLiteral("sys_settings")));
        QVERIFY(!kbCompat.contains(QStringLiteral("current_setting(")));

        const QString ogCompat = buildCnPgVersionAndModeSql(DatabaseKind::OpenGauss);
        QVERIFY(ogCompat.contains(QStringLiteral("pg_database")));
        QVERIFY(ogCompat.contains(QStringLiteral("datcompatibility")));
        QVERIFY(ogCompat.contains(QStringLiteral("pg_settings")));
        QVERIFY(!ogCompat.contains(QStringLiteral("current_setting(")));

        const QString permErr = formatCnPgWdrErrorMessage(QStringLiteral("ERROR: permission denied for schema snapshot"));
        QVERIFY(permErr.contains(QStringLiteral("monitoradmin")));
        QVERIFY(permErr.contains(QStringLiteral("snapshot.snapshot")));
        const QString missingErr = formatCnPgWdrErrorMessage(QStringLiteral("ERROR: relation \"snapshot.snapshot\" does not exist"));
        QVERIFY(missingErr.contains(QStringLiteral("enable_wdr_snapshot")));
        QCOMPARE(formatCnPgWdrErrorMessage(QStringLiteral("timeout")), QStringLiteral("timeout"));

        const QString kbParams = buildCnPgKeyParamsSql(DatabaseKind::Kingbase);
        QVERIFY(kbParams.contains(QStringLiteral("FROM sys_settings")));
        QVERIFY(kbParams.contains(QStringLiteral("case_insensitive")));
        QVERIFY(kbParams.contains(QStringLiteral("ora_input_emptystr_isnull")));

        const QString ogParams = buildCnPgKeyParamsSql(DatabaseKind::GaussDb);
        QVERIFY(ogParams.contains(QStringLiteral("FROM pg_settings")));
        QVERIFY(ogParams.contains(QStringLiteral("enable_wdr_snapshot")));
        QVERIFY(ogParams.contains(QStringLiteral("sql_compatibility")));
    }

    void wdrAndTopSqlBuilders() {
        const QString ogWdr = buildCnPgWdrSnapshotListSql(DatabaseKind::OpenGauss, 999);
        QVERIFY(ogWdr.contains(QStringLiteral("FROM snapshot.snapshot")));
        QVERIFY(ogWdr.contains(QStringLiteral("LIMIT 200")));

        const QString kbWdr = buildCnPgWdrSnapshotListSql(DatabaseKind::Kingbase, 0);
        QVERIFY(kbWdr.contains(QStringLiteral("UNSUPPORTED")));
        QVERIFY(kbWdr.contains(QStringLiteral("sys_stat_statements")));

        QCOMPARE(buildCnPgCreateWdrSnapshotSql(DatabaseKind::OpenGauss),
                 QStringLiteral("SELECT create_wdr_snapshot();"));
        QCOMPARE(buildCnPgCreateWdrSnapshotSql(DatabaseKind::GaussDb),
                 QStringLiteral("SELECT create_wdr_snapshot();"));
        QCOMPARE(buildCnPgCreateWdrSnapshotSql(DatabaseKind::MogDb),
                 QStringLiteral("SELECT create_wdr_snapshot();"));
        QVERIFY_EXCEPTION_THROWN(buildCnPgCreateWdrSnapshotSql(DatabaseKind::Kingbase), std::runtime_error);

        const QString ogTop = buildCnPgTopSql(DatabaseKind::OpenGauss, 25, QStringLiteral("calls"));
        QVERIFY(ogTop.contains(QStringLiteral("FROM DBE_PERF.statement")));
        QVERIFY(ogTop.contains(QStringLiteral("ORDER BY calls DESC")));
        QVERIFY(ogTop.contains(QStringLiteral("LIMIT 25")));

        const QString kbTop = buildCnPgTopSql(DatabaseKind::Kingbase, 0, QStringLiteral("avg_time"));
        QVERIFY(kbTop.contains(QStringLiteral("FROM sys_stat_statements")));
        QVERIFY(kbTop.contains(QStringLiteral("ORDER BY avg_time_ms DESC")));
        QVERIFY(kbTop.contains(QStringLiteral("LIMIT 1")));

        const QString safeSort = buildCnPgTopSql(DatabaseKind::MogDb, 10, QStringLiteral("1; DROP TABLE t"));
        QVERIFY(safeSort.contains(QStringLiteral("ORDER BY total_time_ms DESC")));
        QVERIFY(!safeSort.contains(QStringLiteral("DROP TABLE")));
    }

    void replicationLocksAndTablespaceSqlBuilders() {
        const QString kbRepl = buildCnPgReplicationStatusSql(DatabaseKind::Kingbase);
        QVERIFY(kbRepl.contains(QStringLiteral("FROM sys_stat_replication")));
        const QString ogRepl = buildCnPgReplicationStatusSql(DatabaseKind::OpenGauss);
        QVERIFY(ogRepl.contains(QStringLiteral("FROM pg_stat_replication")));
        QVERIFY(ogRepl.contains(QStringLiteral("pg_xlog_location_diff")));

        const QString kbLock = buildCnPgLockWaitChainSql(DatabaseKind::Kingbase);
        QVERIFY(kbLock.contains(QStringLiteral("FROM sys_locks bl")));
        QVERIFY(kbLock.contains(QStringLiteral("sys_stat_activity")));

        const QString ogLock = buildCnPgLockWaitChainSql(DatabaseKind::GaussDb);
        QVERIFY(ogLock.contains(QStringLiteral("FROM pg_locks bl")));
        QVERIFY(ogLock.contains(QStringLiteral("pg_stat_activity")));

        QCOMPARE(buildCnPgCancelBackendSql(DatabaseKind::Kingbase, 4321),
                 QStringLiteral("SELECT pg_cancel_backend(4321);"));
        QCOMPARE(buildCnPgTerminateBackendSql(DatabaseKind::OpenGauss, 9876),
                 QStringLiteral("SELECT pg_terminate_backend(9876);"));

        QVERIFY_EXCEPTION_THROWN(buildCnPgCancelBackendSql(DatabaseKind::Kingbase, 0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCnPgTerminateBackendSql(DatabaseKind::OpenGauss, -5), std::runtime_error);

        const QString kbTs = buildCnPgTablespacesSql(DatabaseKind::Kingbase);
        QVERIFY(kbTs.contains(QStringLiteral("FROM sys_tablespace")));
        QVERIFY(kbTs.contains(QStringLiteral("sys_tablespace_size")));

        const QString ogTs = buildCnPgTablespacesSql(DatabaseKind::MogDb);
        QVERIFY(ogTs.contains(QStringLiteral("FROM pg_tablespace")));
        QVERIFY(ogTs.contains(QStringLiteral("pg_tablespace_size")));
    }

    void redactedCliBuildersAndValidation() {
        CnPgDumpOptions kbDump;
        kbDump.kind = DatabaseKind::Kingbase;
        kbDump.host = QStringLiteral("10.0.0.12");
        kbDump.port = 54321;
        kbDump.user = QStringLiteral("system");
        kbDump.database = QStringLiteral("biz db");
        kbDump.schema = QStringLiteral("public");
        kbDump.outputPath = QStringLiteral("/backup/biz's.dmp");
        kbDump.format = CnPgDumpFormat::Directory;
        kbDump.jobs = 4;
        kbDump.clean = true;

        const QString kbCmd = buildCnPgDumpCommand(kbDump);
        QVERIFY(kbCmd.contains(QStringLiteral("sys_dump")));
        QVERIFY(kbCmd.contains(QStringLiteral("KBPASSWORD=<PASSWORD>")));
        QVERIFY(kbCmd.contains(QStringLiteral("-W")));
        QVERIFY(kbCmd.contains(QStringLiteral("-F d")));
        QVERIFY(kbCmd.contains(QStringLiteral("-j 4")));
        QVERIFY(kbCmd.contains(QStringLiteral("-c")));
        QVERIFY(kbCmd.contains(QStringLiteral("'biz db'")));
        QVERIFY(kbCmd.contains(QStringLiteral("'/backup/biz'\\''s.dmp'")));

        CnPgDumpOptions ogDump;
        ogDump.kind = DatabaseKind::OpenGauss;
        ogDump.host = QStringLiteral("10.0.0.20");
        ogDump.port = 5432;
        ogDump.user = QStringLiteral("omm");
        ogDump.database = QStringLiteral("appdb");
        ogDump.outputPath = QStringLiteral("/backup/app.dmp");
        ogDump.format = CnPgDumpFormat::Custom;
        ogDump.schemaOnly = true;

        const QString ogCmd = buildCnPgDumpCommand(ogDump);
        QVERIFY(ogCmd.contains(QStringLiteral("gs_dump")));
        QVERIFY(ogCmd.contains(QStringLiteral("PGPASSWORD=<PASSWORD>")));
        QVERIFY(!ogCmd.contains(QStringLiteral("KBPASSWORD")));
        QVERIFY(ogCmd.contains(QStringLiteral("-F c")));
        QVERIFY(ogCmd.contains(QStringLiteral("-s")));
        QVERIFY(ogCmd.contains(QStringLiteral("-W")));

        CnPgRestoreOptions ogRestore;
        ogRestore.kind = DatabaseKind::GaussDb;
        ogRestore.host = QStringLiteral("10.0.0.20");
        ogRestore.port = 8000;
        ogRestore.user = QStringLiteral("root");
        ogRestore.database = QStringLiteral("appdb");
        ogRestore.inputPath = QStringLiteral("/backup/app.dmp");
        ogRestore.format = CnPgDumpFormat::Custom;
        ogRestore.createDb = true;
        ogRestore.jobs = 2;

        const QString ogResCmd = buildCnPgRestoreCommand(ogRestore);
        QVERIFY(ogResCmd.contains(QStringLiteral("gs_restore")));
        QVERIFY(ogResCmd.contains(QStringLiteral("-C")));
        QVERIFY(ogResCmd.contains(QStringLiteral("-j 2")));
        QVERIFY(ogResCmd.contains(QStringLiteral("-W")));
        QVERIFY(ogResCmd.contains(QStringLiteral("<PASSWORD>")));

        CnPgRestoreOptions kbPlainRestore;
        kbPlainRestore.kind = DatabaseKind::Kingbase;
        kbPlainRestore.host = QStringLiteral("127.0.0.1");
        kbPlainRestore.port = 54321;
        kbPlainRestore.user = QStringLiteral("system");
        kbPlainRestore.database = QStringLiteral("appdb");
        kbPlainRestore.inputPath = QStringLiteral("/backup/app.sql");
        kbPlainRestore.format = CnPgDumpFormat::Plain;
        const QString kbPlainCmd = buildCnPgRestoreCommand(kbPlainRestore);
        QVERIFY(kbPlainCmd.contains(QStringLiteral("ksql")));
        QVERIFY(kbPlainCmd.contains(QStringLiteral("-f /backup/app.sql")));

        // Validation rejections
        CnPgDumpOptions bad = ogDump;
        bad.host = QString{};
        QVERIFY_EXCEPTION_THROWN(buildCnPgDumpCommand(bad), std::runtime_error);
        bad = ogDump;
        bad.port = 70000;
        QVERIFY_EXCEPTION_THROWN(buildCnPgDumpCommand(bad), std::runtime_error);
        bad = ogDump;
        bad.outputPath = QStringLiteral("/tmp/bad\nname.dmp");
        QVERIFY_EXCEPTION_THROWN(buildCnPgDumpCommand(bad), std::runtime_error);
        bad = ogDump;
        bad.schemaOnly = true;
        bad.dataOnly = true;
        QVERIFY_EXCEPTION_THROWN(buildCnPgDumpCommand(bad), std::runtime_error);
        bad = ogDump;
        bad.jobs = 128;
        QVERIFY_EXCEPTION_THROWN(buildCnPgDumpCommand(bad), std::runtime_error);
    }

    void queryResultParsers() {
        QueryResult compatRes;
        compatRes.columns = QStringList{
            QStringLiteral("version"), QStringLiteral("current_database"),
            QStringLiteral("compatibility_mode"), QStringLiteral("encoding"),
            QStringLiteral("mode_source")};
        compatRes.rows.append(QVector<QVariant>{
            QStringLiteral("openGauss 6.0.0"), QStringLiteral("crm"),
            QStringLiteral("A"), QStringLiteral("UTF8"),
            QStringLiteral("pg_database.datcompatibility")});
        const auto compat = parseCnPgCompatibility(compatRes);
        QCOMPARE(compat.compatibilityMode, QStringLiteral("A"));
        QCOMPARE(compat.currentDatabase, QStringLiteral("crm"));

        QueryResult paramRes;
        paramRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("setting"), QStringLiteral("unit"),
            QStringLiteral("category"), QStringLiteral("source"), QStringLiteral("short_desc")};
        paramRes.rows.append(QVector<QVariant>{
            QStringLiteral("wal_level"), QStringLiteral("minimal"), QString{},
            QStringLiteral("WAL"), QStringLiteral("default"), QStringLiteral("WAL level")});
        paramRes.rows.append(QVector<QVariant>{
            QStringLiteral("enable_wdr_snapshot"), QStringLiteral("off"), QString{},
            QStringLiteral("WDR"), QStringLiteral("default"), QStringLiteral("WDR toggle")});
        const auto params = parseCnPgParams(paramRes, DatabaseKind::OpenGauss);
        QCOMPARE(int(params.size()), 2);
        QCOMPARE(params.at(0).healthLevel, QStringLiteral("warning"));
        QCOMPARE(params.at(1).healthLevel, QStringLiteral("warning"));

        QueryResult wdrRes;
        wdrRes.columns = QStringList{QStringLiteral("snapshot_id"), QStringLiteral("start_time"),
                                     QStringLiteral("end_time"), QStringLiteral("status")};
        wdrRes.rows.append(QVector<QVariant>{qint64(42), QStringLiteral("2026-01-01 10:00"),
                                             QStringLiteral("2026-01-01 11:00"), QStringLiteral("OK")});
        const auto snaps = parseCnPgWdrSnapshots(wdrRes);
        QCOMPARE(int(snaps.size()), 1);
        QCOMPARE(snaps.at(0).snapshotId, qint64(42));

        QueryResult topRes;
        topRes.columns = QStringList{
            QStringLiteral("unique_sql_id"), QStringLiteral("calls"),
            QStringLiteral("total_time_ms"), QStringLiteral("avg_time_ms"),
            QStringLiteral("rows"), QStringLiteral("user_name"),
            QStringLiteral("db_name"), QStringLiteral("query_text")};
        topRes.rows.append(QVector<QVariant>{
            QStringLiteral("998877"), qint64(120), 450.5, 3.75, qint64(1200),
            QStringLiteral("app"), QStringLiteral("crm"), QStringLiteral("SELECT 1")});
        const auto tops = parseCnPgTopSqlRows(topRes);
        QCOMPARE(int(tops.size()), 1);
        QCOMPARE(tops.at(0).uniqueSqlId, QStringLiteral("998877"));
        QCOMPARE(tops.at(0).calls, qint64(120));

        QueryResult replRes;
        replRes.columns = QStringList{
            QStringLiteral("pid"), QStringLiteral("application_name"),
            QStringLiteral("client_addr"), QStringLiteral("state"),
            QStringLiteral("sync_state"), QStringLiteral("replay_lag"),
            QStringLiteral("write_lag"), QStringLiteral("flush_lag"),
            QStringLiteral("sent_lsn"), QStringLiteral("replay_lsn")};
        replRes.rows.append(QVector<QVariant>{
            qint64(551), QStringLiteral("dn_6002"), QStringLiteral("10.0.0.21"),
            QStringLiteral("Streaming"), QStringLiteral("Sync"), QStringLiteral("0 bytes"),
            QStringLiteral("0 bytes"), QStringLiteral("0 bytes"),
            QStringLiteral("0/3000100"), QStringLiteral("0/3000100")});
        const auto repls = parseCnPgReplicationRows(replRes);
        QCOMPARE(int(repls.size()), 1);
        QCOMPARE(repls.at(0).syncState, QStringLiteral("Sync"));

        QueryResult lockRes;
        lockRes.columns = QStringList{
            QStringLiteral("blocked_pid"), QStringLiteral("blocked_user"),
            QStringLiteral("blocked_query"), QStringLiteral("blocking_pid"),
            QStringLiteral("blocking_user"), QStringLiteral("blocking_query"),
            QStringLiteral("wait_event"), QStringLiteral("lock_mode"),
            QStringLiteral("relation_name")};
        lockRes.rows.append(QVector<QVariant>{
            qint64(100), QStringLiteral("u1"), QStringLiteral("UPDATE t SET a=1"),
            qint64(200), QStringLiteral("u2"), QStringLiteral("DELETE FROM t"),
            QStringLiteral("Lock:tuple"), QStringLiteral("ExclusiveLock"), QStringLiteral("orders")});
        const auto locks = parseCnPgLockWaitRows(lockRes);
        QCOMPARE(int(locks.size()), 1);
        QCOMPARE(locks.at(0).blockingPid, qint64(200));

        QueryResult tsRes;
        tsRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("owner"),
            QStringLiteral("location"), QStringLiteral("size_bytes"),
            QStringLiteral("size_pretty")};
        tsRes.rows.append(QVector<QVariant>{
            QStringLiteral("pg_default"), QStringLiteral("omm"),
            QStringLiteral("/data/base"), qint64(1048576), QStringLiteral("1024 kB")});
        const auto tss = parseCnPgTablespaces(tsRes);
        QCOMPARE(int(tss.size()), 1);
        QCOMPARE(tss.at(0).sizeBytes, qint64(1048576));
    }

    void dialogLifecycleAcrossEnginesAndThemes() {
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };

        // 1. KingbaseES profile
        ConnectionProfile kb;
        kb.name = QStringLiteral("KB Prod");
        kb.driver = DatabaseKind::Kingbase;
        kb.host = QStringLiteral("127.0.0.1");
        kb.port = 54321;
        kb.user = QStringLiteral("system");
        kb.database = QStringLiteral("test");
        kb.password = QStringLiteral("SUPER_SECRET_SHOULD_NEVER_LEAK");

        QPointer<ui::CnPgToolsDialog> kbDlg(new ui::CnPgToolsDialog(kb));
        QVERIFY(!kbDlg.isNull());
        QVERIFY(kbDlg->testAttribute(Qt::WA_DeleteOnClose));
        QVERIFY(kbDlg->headerTitleText().contains(QStringLiteral("KingbaseES")));
        QCOMPARE(kbDlg->headerEngineBadgeText(), QStringLiteral("KingbaseES"));

        QVERIFY(kbDlg->findChild<QListWidget *>(QStringLiteral("cnPgSidebar")) != nullptr);
        QVERIFY(kbDlg->findChild<QStackedWidget *>(QStringLiteral("cnPgPages")) != nullptr);
        QVERIFY(kbDlg->findChild<QPlainTextEdit *>(QStringLiteral("cnPgConsole")) != nullptr);

        for (int i = 0; i < 4; ++i) {
            kbDlg->switchToPage(i);
            QCOMPARE(kbDlg->currentPageIndex(), i);
        }
        kbDlg->previewCompatibilitySql();
        QVERIFY(kbDlg->consoleText().contains(QStringLiteral("SHOW database_mode;")));
        kbDlg->previewDumpCommand();
        QVERIFY(kbDlg->consoleText().contains(QStringLiteral("sys_dump")));
        QVERIFY(kbDlg->consoleText().contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(!kbDlg->consoleText().contains(kb.password));

        kbDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(kbDlg.isNull());

        // 2. openGauss profile + 4-theme live refresh
        ConnectionProfile og;
        og.name = QStringLiteral("OG Staging");
        og.driver = DatabaseKind::OpenGauss;
        og.host = QStringLiteral("127.0.0.1");
        og.port = 5432;
        og.user = QStringLiteral("omm");
        og.database = QStringLiteral("postgres");
        og.password = QStringLiteral("ANOTHER_SECRET_VALUE");

        QPointer<ui::CnPgToolsDialog> ogDlg(new ui::CnPgToolsDialog(og));
        QVERIFY(!ogDlg.isNull());
        QVERIFY(ogDlg->headerTitleText().contains(QStringLiteral("openGauss")));
        QCOMPARE(ogDlg->headerEngineBadgeText(), QStringLiteral("openGauss"));

        for (int i = 0; i < 4; ++i) {
            ogDlg->switchToPage(i);
            QCOMPARE(ogDlg->currentPageIndex(), i);
        }
        ogDlg->previewCompatibilitySql();
        QVERIFY(ogDlg->consoleText().contains(QStringLiteral("SHOW sql_compatibility;")));
        ogDlg->previewDumpCommand();
        QVERIFY(ogDlg->consoleText().contains(QStringLiteral("gs_dump")));
        ogDlg->previewRestoreCommand();
        QVERIFY(ogDlg->consoleText().contains(QStringLiteral("gs_restore")));
        QVERIFY(!ogDlg->consoleText().contains(og.password));

        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            ui::notifyThemeRefreshes();
            ogDlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();

        ogDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(ogDlg.isNull());
    }

    void embeddedPaneExtractsFirstClusterHostAndHidesCloseButton() {
        ConnectionProfile cluster;
        cluster.id = QStringLiteral("og-cluster-1");
        cluster.name = QStringLiteral("openGauss 5.0 集群");
        cluster.driver = DatabaseKind::OpenGauss;
        cluster.host = QStringLiteral("127.0.0.1:25432,127.0.0.1:25433,127.0.0.1:25434");
        cluster.port = 5432;
        cluster.user = QStringLiteral("gaussdb");
        cluster.database = QStringLiteral("opengauss");

        ui::CnPgToolsPane pane(cluster, true);
        QCOMPARE(pane.kind, WorkspaceTabKind::Definition);
        QCOMPARE(pane.connectionKey(), QStringLiteral("og-cluster-1"));
        pane.switchToPage(3);
        QCOMPARE(pane.currentPageIndex(), 3);
        const QJsonObject state = pane.sessionState();
        QCOMPARE(state.value(QStringLiteral("tool")).toString(), QStringLiteral("cnPgDbaTools"));
        QCOMPARE(state.value(QStringLiteral("page")).toInt(), 3);

        auto *hostEdit = pane.findChild<QLineEdit *>(QStringLiteral("cnPgCliHostInput"));
        auto *portSpin = pane.findChild<QSpinBox *>(QStringLiteral("cnPgCliPortSpin"));
        QVERIFY(hostEdit != nullptr);
        QVERIFY(portSpin != nullptr);
        QCOMPARE(hostEdit->text(), QStringLiteral("127.0.0.1"));
        QCOMPARE(portSpin->value(), 25432);
        QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("cnPgCloseBtn")) == nullptr);
    }

    void wdrPermissionGuidanceHelperAndBanner() {
        QVERIFY(isCnPgWdrPermissionError(QStringLiteral("ERROR: permission denied for schema snapshot")));
        QVERIFY(isCnPgWdrPermissionError(QStringLiteral("ERROR: permission denied for function create_wdr_snapshot")));
        QVERIFY(isCnPgWdrPermissionError(formatCnPgWdrErrorMessage(QStringLiteral("permission denied for schema snapshot"))));
        QVERIFY(!isCnPgWdrPermissionError(QStringLiteral("ERROR: relation \"snapshot.snapshot\" does not exist")));
        QVERIFY(!isCnPgWdrPermissionError(QStringLiteral("timeout")));

        const QString simple = buildCnPgWdrGrantGuidanceSql(QStringLiteral("app_user"));
        QVERIFY(simple.contains(QStringLiteral("ALTER USER app_user MONADMIN;")));
        QVERIFY(simple.contains(QStringLiteral("GRANT USAGE ON SCHEMA snapshot TO app_user;")));
        QVERIFY(simple.contains(QStringLiteral("GRANT SELECT ON snapshot.snapshot TO app_user;")));

        const QString special = buildCnPgWdrGrantGuidanceSql(QStringLiteral("App\"Admin"));
        QVERIFY(special.contains(QStringLiteral("ALTER USER \"App\"\"Admin\" MONADMIN;")));

        const QString empty = buildCnPgWdrGrantGuidanceSql(QString{});
        QVERIFY(empty.contains(QStringLiteral("ALTER USER <username> MONADMIN;")));

        ConnectionProfile og;
        og.id = QStringLiteral("og-wdr-test");
        og.driver = DatabaseKind::OpenGauss;
        og.user = QStringLiteral("ops_reader");
        ui::CnPgToolsPane pane(og, true);
        auto *banner = pane.findChild<QFrame *>(QStringLiteral("cnPgWdrPermBanner"));
        auto *sqlLabel = pane.findChild<QLabel *>(QStringLiteral("cnPgWdrGrantSql"));
        auto *copyBtn = pane.findChild<QPushButton *>(QStringLiteral("cnPgCopyWdrGrantBtn"));
        QVERIFY(banner && sqlLabel && copyBtn);
        QVERIFY(banner->isHidden());
        QVERIFY(sqlLabel->text().contains(QStringLiteral("ops_reader")));
        if (auto *cb = QApplication::clipboard()) cb->clear();
        copyBtn->click();
        if (auto *cb = QApplication::clipboard())
            QCOMPARE(cb->text(), buildCnPgWdrGrantGuidanceSql(QStringLiteral("ops_reader")));
    }
};

QTEST_MAIN(CnPgDbaTest)
#include "cn_pg_dba_test.moc"
