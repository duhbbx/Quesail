// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "postgres_tools_dialog.hpp"
#include "quesail/postgres_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <functional>
#include <stdexcept>

using namespace quesail;

class PostgresDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void slowSqlAndExplainBuilders() {
        QVERIFY(buildPostgresVersionCheckSql().contains(QStringLiteral("pg_stat_statements")));
        QVERIFY(buildPostgresVersionCheckSql().contains(QStringLiteral("server_version_num")));

        const QString pg15 = buildPostgresStatStatementsSql(999, QStringLiteral("mean"), false);
        QVERIFY(pg15.contains(QStringLiteral("total_exec_time")));
        QVERIFY(pg15.contains(QStringLiteral("mean_exec_time")));
        QVERIFY(pg15.contains(QStringLiteral("ORDER BY mean_exec_time DESC")));
        QVERIFY(pg15.contains(QStringLiteral("LIMIT 500")));

        const QString pg12 = buildPostgresStatStatementsSql(0, QStringLiteral("calls"), true);
        QVERIFY(pg12.contains(QStringLiteral("total_time AS total_exec_time")));
        QVERIFY(pg12.contains(QStringLiteral("mean_time AS mean_exec_time")));
        QVERIFY(pg12.contains(QStringLiteral("ORDER BY calls DESC")));
        QVERIFY(pg12.contains(QStringLiteral("LIMIT 1")));

        const QString readsSql = buildPostgresStatStatementsSql(25, QStringLiteral("reads"), false);
        QVERIFY(readsSql.contains(QStringLiteral("ORDER BY shared_blks_read DESC")));

        const QString explain = buildPostgresExplainSql(
            QStringLiteral("SELECT * FROM public.orders WHERE note = 'a;b';"),
            true, true, true, true, false);
        QVERIFY(explain.contains(QStringLiteral("EXPLAIN (ANALYZE, BUFFERS)")));
        QVERIFY(explain.contains(QStringLiteral("note = 'a;b'")));

        const QString explainJson = buildPostgresExplainSql(
            QStringLiteral("SELECT 1"), false, false, false, false, true);
        QVERIFY(explainJson.contains(QStringLiteral("COSTS FALSE")));
        QVERIFY(explainJson.contains(QStringLiteral("FORMAT JSON")));
        QVERIFY(!explainJson.contains(QStringLiteral("TIMING FALSE")));
    }

    void maintenanceLocksReplAndExtensionBuilders() {
        const QString bloatSql = buildPostgresTableBloatSql(100, 999, QStringLiteral("app's"));
        QVERIFY(bloatSql.contains(QStringLiteral("pg_stat_user_tables")));
        QVERIFY(bloatSql.contains(QStringLiteral("pg_total_relation_size(relid)")));
        QVERIFY(bloatSql.contains(QStringLiteral("WHERE n_dead_tup >= 100")));
        QVERIFY(bloatSql.contains(QStringLiteral("schemaname = 'app''s'")));
        QVERIFY(bloatSql.contains(QStringLiteral("LIMIT 500")));

        QCOMPARE(quotePostgresIdent(QStringLiteral("my\"table")), QStringLiteral("\"my\"\"table\""));
        QCOMPARE(buildPostgresMaintenanceSql(QStringLiteral("public"), QStringLiteral("orders"),
                                             PostgresMaintenanceAction::Vacuum),
                 QStringLiteral("VACUUM \"public\".\"orders\";"));
        QCOMPARE(buildPostgresMaintenanceSql(QStringLiteral("public"), QStringLiteral("orders"),
                                             PostgresMaintenanceAction::VacuumAnalyze),
                 QStringLiteral("VACUUM (ANALYZE) \"public\".\"orders\";"));
        QCOMPARE(buildPostgresMaintenanceSql(QStringLiteral("public"), QStringLiteral("orders"),
                                             PostgresMaintenanceAction::VacuumFull),
                 QStringLiteral("VACUUM (FULL, ANALYZE) \"public\".\"orders\";"));
        QCOMPARE(buildPostgresMaintenanceSql(QStringLiteral("public"), QStringLiteral("orders"),
                                             PostgresMaintenanceAction::Analyze),
                 QStringLiteral("ANALYZE \"public\".\"orders\";"));
        QCOMPARE(buildPostgresMaintenanceSql(QStringLiteral("public"), QStringLiteral("orders"),
                                             PostgresMaintenanceAction::ReindexTable),
                 QStringLiteral("REINDEX TABLE \"public\".\"orders\";"));

        const QString locksSql = buildPostgresLockWaitsSql(40);
        QVERIFY(locksSql.contains(QStringLiteral("pg_catalog.pg_locks")));
        QVERIFY(locksSql.contains(QStringLiteral("pg_catalog.pg_stat_activity")));
        QVERIFY(locksSql.contains(QStringLiteral("blocked_pid")));
        QVERIFY(locksSql.contains(QStringLiteral("blocking_pid")));
        QVERIFY(locksSql.contains(QStringLiteral("LIMIT 40")));

        const QString idleSql = buildPostgresIdleInTxSql(30);
        QVERIFY(idleSql.contains(QStringLiteral("idle in transaction")));
        QVERIFY(idleSql.contains(QStringLiteral("LIMIT 30")));

        QCOMPARE(buildPostgresCancelBackendSql(1234), QStringLiteral("SELECT pg_cancel_backend(1234);"));
        QCOMPARE(buildPostgresTerminateBackendSql(5678), QStringLiteral("SELECT pg_terminate_backend(5678);"));

        QVERIFY(buildPostgresReplicationSql().contains(QStringLiteral("pg_stat_replication")));
        QVERIFY(buildPostgresReplicationSql().contains(QStringLiteral("replay_lag")));
        QVERIFY(buildPostgresPublicationsSql().contains(QStringLiteral("pg_publication")));
        QVERIFY(buildPostgresSubscriptionsSql().contains(QStringLiteral("pg_subscription")));
        QVERIFY(buildPostgresReplicationSlotsSql().contains(QStringLiteral("pg_replication_slots")));
        QVERIFY(buildPostgresExtensionsSql().contains(QStringLiteral("pg_extension")));

        QCOMPARE(buildPostgresCreateExtensionSql(QStringLiteral("timescaledb"), QStringLiteral("public"), true),
                 QStringLiteral("CREATE EXTENSION IF NOT EXISTS \"timescaledb\" SCHEMA \"public\";"));
        QCOMPARE(buildPostgresDropExtensionSql(QStringLiteral("timescaledb"), true, true),
                 QStringLiteral("DROP EXTENSION IF EXISTS \"timescaledb\" CASCADE;"));
    }

    void validationRejectsInvalidInputs() {
        auto expectThrow = [](const std::function<void()> &fn) {
            bool threw = false;
            try {
                fn();
            } catch (const std::exception &) {
                threw = true;
            }
            QVERIFY(threw);
        };

        expectThrow([] { quotePostgresIdent(QStringLiteral("   ")); });
        expectThrow([] { quotePostgresIdent(QStringLiteral("users; DROP TABLE users;--")); });
        expectThrow([] { quotePostgresIdent(QStringLiteral("bad/*comment*/name")); });
        expectThrow([] { quotePostgresIdent(QStringLiteral("bad\nident")); });

        expectThrow([] { buildPostgresExplainSql(QStringLiteral("  ")); });
        expectThrow([] { buildPostgresExplainSql(QStringLiteral("SELECT 1; DROP TABLE users")); });
        expectThrow([] { buildPostgresExplainSql(QString::fromLatin1("SELECT 1\0", 9), true); });

        expectThrow([] { buildPostgresCancelBackendSql(0); });
        expectThrow([] { buildPostgresCancelBackendSql(-5); });
        expectThrow([] { buildPostgresTerminateBackendSql(0); });
        expectThrow([] { buildPostgresTerminateBackendSql(-42); });

        expectThrow([] { buildPostgresMaintenanceSql(QStringLiteral("public"), QStringLiteral(""),
                                                     PostgresMaintenanceAction::Vacuum); });
        expectThrow([] { buildPostgresCreateExtensionSql(QStringLiteral("pg;drop")); });
        expectThrow([] { buildPostgresDropExtensionSql(QStringLiteral("")); });

        PostgresDumpOptions badDump;
        badDump.database = QStringLiteral("app");
        badDump.outputPath = QStringLiteral("out.dump");
        badDump.schemaOnly = true;
        badDump.dataOnly = true;
        expectThrow([&] { buildPostgresDumpCommand(badDump); });

        badDump.schemaOnly = false;
        badDump.dataOnly = false;
        badDump.port = 70000;
        expectThrow([&] { buildPostgresDumpCommand(badDump); });

        badDump.port = 5432;
        badDump.outputPath = QStringLiteral("bad\npath");
        expectThrow([&] { buildPostgresDumpCommand(badDump); });
    }

    void queryResultParsers() {
        // 1. Stat statements status (PG 15 installed vs PG 12 legacy vs missing)
        QueryResult verRes;
        verRes.columns = QStringList{
            QStringLiteral("server_version_num"), QStringLiteral("server_version"),
            QStringLiteral("installed"), QStringLiteral("extversion")
        };
        verRes.rows.append(QVector<QVariant>{150004, QStringLiteral("15.4"), true, QStringLiteral("1.10")});
        const auto s15 = parsePostgresStatStatementsStatus(verRes);
        QVERIFY(s15.installed);
        QVERIFY(s15.usesExecTimeColumns);
        QCOMPARE(s15.extensionVersion, QStringLiteral("1.10"));

        verRes.rows.clear();
        verRes.rows.append(QVector<QVariant>{120015, QStringLiteral("12.15"), QStringLiteral("t"), QStringLiteral("1.7")});
        const auto s12 = parsePostgresStatStatementsStatus(verRes);
        QVERIFY(s12.installed);
        QVERIFY(!s12.usesExecTimeColumns);
        QVERIFY(s12.note.contains(QStringLiteral("total_time")));

        verRes.rows.clear();
        verRes.rows.append(QVector<QVariant>{160001, QStringLiteral("16.1"), false, QStringLiteral("")});
        const auto sMiss = parsePostgresStatStatementsStatus(verRes);
        QVERIFY(!sMiss.installed);

        // 2. Slow SQL (legacy columns + computed cache hit ratio)
        QueryResult slowRes;
        slowRes.columns = QStringList{
            QStringLiteral("queryid"), QStringLiteral("query"), QStringLiteral("calls"),
            QStringLiteral("total_time"), QStringLiteral("mean_time"), QStringLiteral("rows"),
            QStringLiteral("shared_blks_hit"), QStringLiteral("shared_blks_read")
        };
        slowRes.rows.append(QVector<QVariant>{
            QStringLiteral("101"), QStringLiteral("SELECT * FROM orders"),
            100, 1250.5, 12.505, 500, 900, 100
        });
        const auto slowRows = parsePostgresSlowSqlRows(slowRes);
        QCOMPARE(int(slowRows.size()), 1);
        QCOMPARE(slowRows.at(0).totalExecTimeMs, 1250.5);
        QCOMPARE(slowRows.at(0).cacheHitRatio, 90.0);

        // 3. Table bloat
        QueryResult bloatRes;
        bloatRes.columns = QStringList{
            QStringLiteral("schemaname"), QStringLiteral("relname"),
            QStringLiteral("n_live_tup"), QStringLiteral("n_dead_tup"),
            QStringLiteral("total_size_bytes"), QStringLiteral("last_analyze")
        };
        bloatRes.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("big_log"), 5000, 15000, 10485760, QStringLiteral("")});
        bloatRes.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("users"), 1000, 200, 65536, QStringLiteral("2026-01-01")});
        const auto bloatRows = parsePostgresTableBloatRows(bloatRes);
        QCOMPARE(int(bloatRows.size()), 2);
        QCOMPARE(bloatRows.at(0).recommendedAction, QStringLiteral("VACUUM FULL"));
        QCOMPARE(bloatRows.at(1).recommendedAction, QStringLiteral("VACUUM ANALYZE"));

        // 4. Lock waits & Idle in transaction
        QueryResult lockRes;
        lockRes.columns = QStringList{
            QStringLiteral("blocked_pid"), QStringLiteral("blocked_user"),
            QStringLiteral("blocking_pid"), QStringLiteral("blocking_user"),
            QStringLiteral("wait_event_type"), QStringLiteral("wait_event"),
            QStringLiteral("state"), QStringLiteral("duration_ms"),
            QStringLiteral("blocked_query"), QStringLiteral("blocking_query")
        };
        lockRes.rows.append(QVector<QVariant>{
            200, QStringLiteral("app"), 100, QStringLiteral("admin"),
            QStringLiteral("Lock"), QStringLiteral("relation"), QStringLiteral("active"),
            4200.5, QStringLiteral("UPDATE t SET a=1"), QStringLiteral("ALTER TABLE t ADD c int")
        });
        const auto locks = parsePostgresLockWaits(lockRes);
        QCOMPARE(int(locks.size()), 1);
        QCOMPARE(locks.at(0).blockingPid, qint64(100));
        QCOMPARE(locks.at(0).waitEvent, QStringLiteral("relation"));

        QueryResult idleRes;
        idleRes.columns = QStringList{
            QStringLiteral("pid"), QStringLiteral("usename"), QStringLiteral("application_name"),
            QStringLiteral("client_addr"), QStringLiteral("state"), QStringLiteral("duration_ms"), QStringLiteral("query")
        };
        idleRes.rows.append(QVector<QVariant>{
            305, QStringLiteral("svc"), QStringLiteral("worker"), QStringLiteral("10.0.0.5"),
            QStringLiteral("idle in transaction"), 9500.0, QStringLiteral("BEGIN")
        });
        const auto idles = parsePostgresIdleInTx(idleRes);
        QCOMPARE(int(idles.size()), 1);
        QCOMPARE(idles.at(0).pid, qint64(305));

        // 5. Replication, Pub/Sub, Slots, Extensions
        QueryResult replRes;
        replRes.columns = QStringList{
            QStringLiteral("pid"), QStringLiteral("application_name"), QStringLiteral("usename"),
            QStringLiteral("client_addr"), QStringLiteral("state"), QStringLiteral("sync_state"),
            QStringLiteral("write_lag"), QStringLiteral("flush_lag"), QStringLiteral("replay_lag")
        };
        replRes.rows.append(QVector<QVariant>{
            401, QStringLiteral("standby-1"), QStringLiteral("repl"), QStringLiteral("10.0.0.9"),
            QStringLiteral("streaming"), QStringLiteral("sync"),
            QStringLiteral("00:00:00.01"), QStringLiteral("00:00:00.02"), QStringLiteral("00:00:00.03")
        });
        const auto repls = parsePostgresReplication(replRes);
        QCOMPARE(int(repls.size()), 1);
        QCOMPARE(repls.at(0).syncState, QStringLiteral("sync"));

        QueryResult pubRes;
        pubRes.columns = QStringList{QStringLiteral("name"), QStringLiteral("owner"), QStringLiteral("enabled"), QStringLiteral("details")};
        pubRes.rows.append(QVector<QVariant>{QStringLiteral("pub_orders"), QStringLiteral("postgres"), true, QStringLiteral("alltables=true")});
        const auto pubs = parsePostgresPubSub(pubRes, QStringLiteral("PUBLICATION"));
        QCOMPARE(int(pubs.size()), 1);
        QCOMPARE(pubs.at(0).kind, QStringLiteral("PUBLICATION"));

        QueryResult slotRes;
        slotRes.columns = QStringList{
            QStringLiteral("slot_name"), QStringLiteral("slot_type"), QStringLiteral("database"),
            QStringLiteral("active"), QStringLiteral("active_pid"), QStringLiteral("restart_lsn")
        };
        slotRes.rows.append(QVector<QVariant>{QStringLiteral("sub_slot"), QStringLiteral("logical"), QStringLiteral("app"), true, 512, QStringLiteral("0/1A2B3C")});
        const auto repSlots = parsePostgresReplicationSlots(slotRes);
        QCOMPARE(int(repSlots.size()), 1);
        QVERIFY(repSlots.at(0).active);

        QueryResult extRes;
        extRes.columns = QStringList{QStringLiteral("name"), QStringLiteral("version"), QStringLiteral("schema_name"), QStringLiteral("description")};
        extRes.rows.append(QVector<QVariant>{QStringLiteral("timescaledb"), QStringLiteral("2.14.0"), QStringLiteral("public"), QStringLiteral("Time-series")});
        const auto exts = parsePostgresExtensions(extRes);
        QCOMPARE(int(exts.size()), 1);
        QCOMPARE(exts.at(0).name, QStringLiteral("timescaledb"));
    }

    void redactedBackupCliGeneration() {
        PostgresDumpOptions dump;
        dump.host = QStringLiteral("db.internal");
        dump.port = 5433;
        dump.username = QStringLiteral("backup_user");
        dump.database = QStringLiteral("app'db");
        dump.outputPath = QStringLiteral("/tmp/app_dir");
        dump.format = PostgresBackupFormat::Directory;
        dump.jobs = 4;
        dump.schemaFilter = QStringLiteral("public");

        const QString dumpCmd = buildPostgresDumpCommand(dump);
        QVERIFY(dumpCmd.contains(QStringLiteral("PGPASSWORD='<PASSWORD>'")));
        QVERIFY(dumpCmd.contains(QStringLiteral("pg_dump")));
        QVERIFY(dumpCmd.contains(QStringLiteral("-F d")));
        QVERIFY(dumpCmd.contains(QStringLiteral("-j 4")));
        QVERIFY(dumpCmd.contains(QStringLiteral("'app'\\''db'")));

        dump.format = PostgresBackupFormat::Custom;
        dump.interactivePasswordPrompt = true;
        dump.schemaOnly = true;
        const QString customCmd = buildPostgresDumpCommand(dump);
        QVERIFY(customCmd.contains(QStringLiteral("-W")));
        QVERIFY(customCmd.contains(QStringLiteral("-F c")));
        QVERIFY(customCmd.contains(QStringLiteral("--schema-only")));
        QVERIFY(!customCmd.contains(QStringLiteral("-j 4")));

        PostgresRestoreOptions restore;
        restore.host = QStringLiteral("db.internal");
        restore.port = 5432;
        restore.username = QStringLiteral("postgres");
        restore.database = QStringLiteral("app_restore");
        restore.inputPath = QStringLiteral("/tmp/app.dump");
        restore.format = PostgresBackupFormat::Custom;
        restore.clean = true;
        restore.noOwner = true;
        restore.jobs = 2;

        const QString restoreCmd = buildPostgresRestoreCommand(restore);
        QVERIFY(restoreCmd.contains(QStringLiteral("PGPASSWORD='<PASSWORD>'")));
        QVERIFY(restoreCmd.contains(QStringLiteral("pg_restore")));
        QVERIFY(restoreCmd.contains(QStringLiteral("--clean --if-exists")));
        QVERIFY(restoreCmd.contains(QStringLiteral("--no-owner")));
        QVERIFY(restoreCmd.contains(QStringLiteral("-j 2")));

        restore.format = PostgresBackupFormat::Plain;
        restore.inputPath = QStringLiteral("/tmp/app.sql");
        const QString plainCmd = buildPostgresRestoreCommand(restore);
        QVERIFY(plainCmd.contains(QStringLiteral("psql")));
        QVERIFY(plainCmd.contains(QStringLiteral("ON_ERROR_STOP=1")));
    }

    void dialogOffscreenLifecycleAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test PostgreSQL");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 5432;
        profile.user = QStringLiteral("postgres");
        profile.database = QStringLiteral("app_db");

        QPointer<ui::PostgresToolsDialog> dlg(new ui::PostgresToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("postgresSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("postgresPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("postgresConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(sidebar->count(), 4);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            dlg->switchToPage(i);
            QCOMPARE(dlg->currentPageIndex(), i);
            QCOMPARE(pages->currentIndex(), i);
        }

        dlg->switchToPage(0);
        if (auto *btn = dlg->findChild<QPushButton *>(QStringLiteral("postgresPreviewSlowSqlBtn")))
            btn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("pg_stat_statements")));

        dlg->switchToPage(3);
        if (auto *dumpBtn = dlg->findChild<QPushButton *>(QStringLiteral("postgresGenDumpBtn")))
            dumpBtn->click();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("pg_dump")));
        QVERIFY(dlg->consoleText().contains(QStringLiteral("<PASSWORD>")));

        if (auto *restoreBtn = dlg->findChild<QPushButton *>(QStringLiteral("postgresGenRestoreBtn")))
            restoreBtn->click();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("pg_restore")));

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

QTEST_MAIN(PostgresDbaTest)
#include "postgres_dba_test.moc"
