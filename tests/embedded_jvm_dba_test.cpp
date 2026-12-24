// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "embedded_jvm_tools_dialog.hpp"
#include "quesail/embedded_jvm_dba.hpp"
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
#include <stdexcept>

using namespace quesail;

class EmbeddedJvmDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineMetadataAndRedaction() {
        QVERIFY(EmbeddedJvmDbaIsSupported(DatabaseKind::H2));
        QVERIFY(EmbeddedJvmDbaIsSupported(DatabaseKind::H2Legacy));
        QVERIFY(EmbeddedJvmDbaIsSupported(DatabaseKind::HsqlDb));
        QVERIFY(EmbeddedJvmDbaIsSupported(DatabaseKind::Derby));
        QVERIFY(!EmbeddedJvmDbaIsSupported(DatabaseKind::MySQL));
        QVERIFY(!EmbeddedJvmDbaIsSupported(DatabaseKind::SQLite));

        QCOMPARE(EmbeddedJvmDbaEngineKey(DatabaseKind::H2), QStringLiteral("h2"));
        QCOMPARE(EmbeddedJvmDbaEngineKey(DatabaseKind::H2Legacy), QStringLiteral("h2_legacy"));
        QCOMPARE(EmbeddedJvmDbaEngineKey(DatabaseKind::HsqlDb), QStringLiteral("hsqldb"));
        QCOMPARE(EmbeddedJvmDbaEngineKey(DatabaseKind::Derby), QStringLiteral("derby"));

        QCOMPARE(EmbeddedJvmDbaQuoteIdentifier(QStringLiteral("MY\"TBL")),
                 QStringLiteral("\"MY\"\"TBL\""));
        QCOMPARE(EmbeddedJvmDbaQuoteLiteral(QStringLiteral("it's")),
                 QStringLiteral("'it''s'"));

        const QString redactedUrl = EmbeddedJvmDbaRedactSecrets(
            QStringLiteral("jdbc:h2:tcp://localhost/db;password=SuperSecret;USER=sa;pass='abc'"));
        QVERIFY(!redactedUrl.contains(QStringLiteral("SuperSecret")));
        QVERIFY(!redactedUrl.contains(QStringLiteral("abc")));
        QVERIFY(redactedUrl.contains(QStringLiteral("password=<PASSWORD>")));
        QVERIFY(redactedUrl.contains(QStringLiteral("pass=<PASSWORD>")));
        QVERIFY(redactedUrl.contains(QStringLiteral("USER=sa")));

        const QString redactedCli = EmbeddedJvmDbaRedactSecrets(
            QStringLiteral("tool -P MyPass -p KeepPortFlag --password \"LongPass\" bypass=ok"));
        QVERIFY(!redactedCli.contains(QStringLiteral("MyPass")));
        QVERIFY(!redactedCli.contains(QStringLiteral("LongPass")));
        QVERIFY(redactedCli.contains(QStringLiteral("-P <PASSWORD>")));
        QVERIFY(redactedCli.contains(QStringLiteral("-p KeepPortFlag")));
        QVERIFY(redactedCli.contains(QStringLiteral("bypass=ok")));
    }

    void sqlBuildersAllFourEngines() {
        // H2 & H2Legacy
        for (const DatabaseKind kind : {DatabaseKind::H2, DatabaseKind::H2Legacy}) {
            QVERIFY(EmbeddedJvmDbaBuildSettingsSql(kind, 999)
                        .contains(QStringLiteral("INFORMATION_SCHEMA.SETTINGS")));
            QVERIFY(EmbeddedJvmDbaBuildSettingsSql(kind, 999).contains(QStringLiteral("LIMIT 500;")));
            QCOMPARE(EmbeddedJvmDbaBuildCompactSql(kind, QStringLiteral("shutdown_compact")),
                     QStringLiteral("SHUTDOWN COMPACT;"));
            QCOMPARE(EmbeddedJvmDbaBuildCompactSql(kind, QStringLiteral("shutdown_defrag")),
                     QStringLiteral("SHUTDOWN DEFRAG;"));
            QCOMPARE(EmbeddedJvmDbaBuildCompactSql(kind, QStringLiteral("checkpoint_sync")),
                     QStringLiteral("CHECKPOINT SYNC;"));
            QVERIFY(EmbeddedJvmDbaBuildSessionsSql(kind, 50)
                        .contains(QStringLiteral("INFORMATION_SCHEMA.SESSIONS")));
            QVERIFY(EmbeddedJvmDbaBuildLocksSql(kind, 50)
                        .contains(QStringLiteral("INFORMATION_SCHEMA.LOCKS")));
            QVERIFY(EmbeddedJvmDbaBuildTransactionsSql(kind, 50)
                        .contains(QStringLiteral("INFORMATION_SCHEMA.SESSIONS")));
            QCOMPARE(EmbeddedJvmDbaBuildBackupSql(kind, QStringLiteral("/tmp/h2_bk.zip")),
                     QStringLiteral("BACKUP TO '/tmp/h2_bk.zip';"));
            QCOMPARE(EmbeddedJvmDbaBuildExportScriptSql(kind, QStringLiteral("/tmp/out.sql"), false, true),
                     QStringLiteral("SCRIPT NODATA TO '/tmp/out.sql' COMPRESSION GZIP;"));
            QCOMPARE(EmbeddedJvmDbaBuildRunScriptSql(kind, QStringLiteral("/tmp/in.sql"), true),
                     QStringLiteral("RUNSCRIPT FROM '/tmp/in.sql' COMPRESSION GZIP;"));
            QCOMPARE(EmbeddedJvmDbaBuildAnalyzeSql(kind, {}, {}, 0), QStringLiteral("ANALYZE;"));
            QCOMPARE(EmbeddedJvmDbaBuildAnalyzeSql(kind, {}, {}, 5000),
                     QStringLiteral("ANALYZE SAMPLE_SIZE 5000;"));
            QCOMPARE(EmbeddedJvmDbaBuildTraceLevelSql(kind, QStringLiteral("file"), 2),
                     QStringLiteral("SET TRACE_LEVEL_FILE 2;"));
            QCOMPARE(EmbeddedJvmDbaBuildTraceLevelSql(kind, QStringLiteral("system_out"), 3),
                     QStringLiteral("SET TRACE_LEVEL_SYSTEM_OUT 3;"));
        }

        // HSQLDB
        QVERIFY(EmbeddedJvmDbaBuildSettingsSql(DatabaseKind::HsqlDb, 20)
                    .contains(QStringLiteral("INFORMATION_SCHEMA.SYSTEM_PROPERTIES")));
        QCOMPARE(EmbeddedJvmDbaBuildCompactSql(DatabaseKind::HsqlDb, QStringLiteral("checkpoint_defrag")),
                 QStringLiteral("CHECKPOINT DEFRAG;"));
        QVERIFY(EmbeddedJvmDbaBuildSessionsSql(DatabaseKind::HsqlDb, 20)
                    .contains(QStringLiteral("INFORMATION_SCHEMA.SYSTEM_SESSIONS")));
        QVERIFY(EmbeddedJvmDbaBuildLocksSql(DatabaseKind::HsqlDb, 20)
                    .contains(QStringLiteral("INFORMATION_SCHEMA.SYSTEM_SESSIONS")));
        QCOMPARE(EmbeddedJvmDbaBuildBackupSql(DatabaseKind::HsqlDb, QStringLiteral("/tmp/hsql/"), true),
                 QStringLiteral("BACKUP DATABASE TO '/tmp/hsql/' BLOCKING;"));
        QCOMPARE(EmbeddedJvmDbaBuildBackupSql(DatabaseKind::HsqlDb, QStringLiteral("/tmp/hsql/"), false),
                 QStringLiteral("BACKUP DATABASE TO '/tmp/hsql/' NOT BLOCKING;"));
        QCOMPARE(EmbeddedJvmDbaBuildExportScriptSql(DatabaseKind::HsqlDb, QStringLiteral("/tmp/hsql.sql")),
                 QStringLiteral("SCRIPT '/tmp/hsql.sql';"));
        QVERIFY(EmbeddedJvmDbaBuildRunScriptSql(DatabaseKind::HsqlDb, QStringLiteral("/tmp/hsql.sql"))
                    .contains(QStringLiteral("SqlTool")));
        QVERIFY(EmbeddedJvmDbaBuildAnalyzeSql(DatabaseKind::HsqlDb)
                    .contains(QStringLiteral("INFORMATION_SCHEMA.SYSTEM_TABLESTATS")));
        QCOMPARE(EmbeddedJvmDbaBuildTraceLevelSql(DatabaseKind::HsqlDb, QStringLiteral("event"), 2),
                 QStringLiteral("SET DATABASE EVENT LOG LEVEL 2;"));
        QCOMPARE(EmbeddedJvmDbaBuildTraceLevelSql(DatabaseKind::HsqlDb, QStringLiteral("sql"), 3),
                 QStringLiteral("SET DATABASE EVENT LOG SQL LEVEL 3;"));

        // Derby
        QVERIFY(EmbeddedJvmDbaBuildSettingsSql(DatabaseKind::Derby, 25)
                    .contains(QStringLiteral("SYSCS_DIAG.DATABASE_PROPERTIES")));
        QCOMPARE(EmbeddedJvmDbaBuildCompactSql(DatabaseKind::Derby,
                                               QStringLiteral("compress_table"),
                                               QStringLiteral("APP"),
                                               QStringLiteral("ORDERS"),
                                               true),
                 QStringLiteral("CALL SYSCS_UTIL.SYSCS_COMPRESS_TABLE('APP', 'ORDERS', 1);"));
        QCOMPARE(EmbeddedJvmDbaBuildCompactSql(DatabaseKind::Derby,
                                               QStringLiteral("inplace_compress"),
                                               QStringLiteral("APP"),
                                               QStringLiteral("ORDERS"),
                                               false),
                 QStringLiteral("CALL SYSCS_UTIL.SYSCS_INPLACE_COMPRESS_TABLE('APP', 'ORDERS', 0, 0, 0);"));
        QVERIFY(EmbeddedJvmDbaBuildLocksSql(DatabaseKind::Derby, 25)
                    .contains(QStringLiteral("SYSCS_DIAG.LOCK_TABLE")));
        QVERIFY(EmbeddedJvmDbaBuildTransactionsSql(DatabaseKind::Derby, 25)
                    .contains(QStringLiteral("SYSCS_DIAG.TRANSACTION_TABLE")));
        QCOMPARE(EmbeddedJvmDbaBuildBackupSql(DatabaseKind::Derby, QStringLiteral("/tmp/derby_bk")),
                 QStringLiteral("CALL SYSCS_UTIL.SYSCS_BACKUP_DATABASE('/tmp/derby_bk');"));
        QCOMPARE(EmbeddedJvmDbaBuildExportScriptSql(DatabaseKind::Derby,
                                                    QStringLiteral("/tmp/orders.del"),
                                                    true,
                                                    false,
                                                    QStringLiteral("APP"),
                                                    QStringLiteral("ORDERS")),
                 QStringLiteral("CALL SYSCS_UTIL.SYSCS_EXPORT_TABLE('APP', 'ORDERS', '/tmp/orders.del', NULL, NULL, 'UTF-8');"));
        QVERIFY(EmbeddedJvmDbaBuildRunScriptSql(DatabaseKind::Derby, QStringLiteral("/tmp/derby.sql"))
                    .contains(QStringLiteral("ij")));
        QCOMPARE(EmbeddedJvmDbaBuildAnalyzeSql(DatabaseKind::Derby,
                                               QStringLiteral("APP"),
                                               QStringLiteral("ORDERS")),
                 QStringLiteral("CALL SYSCS_UTIL.SYSCS_UPDATE_STATISTICS('APP', 'ORDERS', NULL);"));
        QCOMPARE(EmbeddedJvmDbaBuildTraceLevelSql(DatabaseKind::Derby, QStringLiteral("log_statement"), 1),
                 QStringLiteral("CALL SYSCS_UTIL.SYSCS_SET_DATABASE_PROPERTY('derby.language.logStatementText', 'true');"));
        QCOMPARE(EmbeddedJvmDbaBuildTraceLevelSql(DatabaseKind::Derby, QStringLiteral("deadlock_trace"), 0),
                 QStringLiteral("CALL SYSCS_UTIL.SYSCS_SET_DATABASE_PROPERTY('derby.locks.deadlockTrace', 'false');"));
    }

    void cliTemplatesNeverLeakPasswords() {
        const QString secret = QStringLiteral("UltraSecretPass!99");
        struct Case {
            DatabaseKind kind;
            int port;
            QString expectedClass;
        };
        const QVector<Case> cases = {
            {DatabaseKind::H2, 9092, QStringLiteral("org.h2.tools.Shell")},
            {DatabaseKind::H2Legacy, 9092, QStringLiteral("org.h2.tools.Shell")},
            {DatabaseKind::HsqlDb, 9001, QStringLiteral("org.hsqldb.cmdline.SqlTool")},
            {DatabaseKind::Derby, 1527, QStringLiteral("org.apache.derby.tools.ij")}
        };
        for (int i = 0; i < int(cases.size()); ++i) {
            ConnectionProfile p;
            p.driver = cases.at(i).kind;
            p.host = QStringLiteral("127.0.0.1");
            p.port = cases.at(i).port;
            p.database = QStringLiteral("demo");
            p.user = QStringLiteral("admin");
            p.password = secret;
            p.jdbcConnectionUrl = QStringLiteral("jdbc:test://127.0.0.1:%1/demo;password=%2")
                                      .arg(cases.at(i).port)
                                      .arg(secret);
            const QString cli = EmbeddedJvmDbaBuildCliCommand(p, {}, QStringLiteral("/tmp/run.sql"));
            QVERIFY(cli.contains(cases.at(i).expectedClass));
            QVERIFY(cli.contains(QStringLiteral("<PASSWORD>")));
            QVERIFY(!cli.contains(secret));
        }
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(EmbeddedJvmDbaBuildSettingsSql(DatabaseKind::MySQL), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(EmbeddedJvmDbaQuoteIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(EmbeddedJvmDbaQuoteIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(EmbeddedJvmDbaQuoteLiteral(QStringLiteral("bad\nval")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildCompactSql(DatabaseKind::H2, QStringLiteral("drop_all")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildCompactSql(DatabaseKind::Derby, QStringLiteral("compress_table"), QStringLiteral("APP"), QString{}),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildBackupSql(DatabaseKind::H2, QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildBackupSql(DatabaseKind::H2, QStringLiteral("/tmp/bk.zip;DROP TABLE t")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildRunScriptSql(DatabaseKind::H2, QStringLiteral("/tmp/a\nb.sql")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildAnalyzeSql(DatabaseKind::H2, {}, {}, -10), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildAnalyzeSql(DatabaseKind::Derby, QStringLiteral("APP"), QString{}),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildTraceLevelSql(DatabaseKind::H2, QStringLiteral("file"), 5),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildTraceLevelSql(DatabaseKind::HsqlDb, QStringLiteral("sql"), 4),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            EmbeddedJvmDbaBuildTraceLevelSql(DatabaseKind::Derby, QStringLiteral("log_statement"), 2),
            std::runtime_error);
    }

    void queryResultParsers() {
        // Settings
        QueryResult settingsRes;
        settingsRes.columns = QStringList{QStringLiteral("SETTING_NAME"), QStringLiteral("SETTING_VALUE")};
        settingsRes.rows.append(QVector<QVariant>{QStringLiteral("CACHE_SIZE"), QStringLiteral("65536")});
        const auto settings = EmbeddedJvmDbaParseSettings(settingsRes);
        QCOMPARE(int(settings.size()), 1);
        QCOMPARE(settings.at(0).name, QStringLiteral("CACHE_SIZE"));
        QCOMPARE(settings.at(0).value, QStringLiteral("65536"));

        // H2 2.x Sessions
        QueryResult h2SessRes;
        h2SessRes.columns = QStringList{
            QStringLiteral("SESSION_ID"), QStringLiteral("USER_NAME"), QStringLiteral("SESSION_START"),
            QStringLiteral("CURRENT_COMMAND_SQL"), QStringLiteral("SESSION_STATE"), QStringLiteral("CLIENT_INFO")};
        h2SessRes.rows.append(QVector<QVariant>{
            QStringLiteral("7"), QStringLiteral("SA"), QStringLiteral("2026-01-01 10:00:00"),
            QStringLiteral("SELECT 1"), QStringLiteral("RUNNING"), QStringLiteral("tcp")});
        const auto h2Sess = EmbeddedJvmDbaParseSessions(DatabaseKind::H2, h2SessRes);
        QCOMPARE(int(h2Sess.size()), 1);
        QCOMPARE(h2Sess.at(0).sessionId, QStringLiteral("7"));
        QCOMPARE(h2Sess.at(0).currentSql, QStringLiteral("SELECT 1"));

        // H2Legacy Locks
        QueryResult lockRes;
        lockRes.columns = QStringList{
            QStringLiteral("SESSION_ID"), QStringLiteral("TABLE_NAME"),
            QStringLiteral("LOCK_TYPE"), QStringLiteral("MODE")};
        lockRes.rows.append(QVector<QVariant>{
            QStringLiteral("3"), QStringLiteral("ORDERS"), QStringLiteral("WRITE"), QStringLiteral("EXCLUSIVE")});
        const auto locks = EmbeddedJvmDbaParseLocks(DatabaseKind::H2Legacy, lockRes);
        QCOMPARE(int(locks.size()), 1);
        QCOMPARE(locks.at(0).tableOrResource, QStringLiteral("ORDERS"));
        QCOMPARE(locks.at(0).lockMode, QStringLiteral("EXCLUSIVE"));

        // Derby Transactions
        QueryResult txRes;
        txRes.columns = QStringList{
            QStringLiteral("XID"), QStringLiteral("GLOBAL_XID"), QStringLiteral("USERNAME"),
            QStringLiteral("TYPE"), QStringLiteral("STATUS"), QStringLiteral("FIRST_INSTANT"),
            QStringLiteral("SQL_TEXT")};
        txRes.rows.append(QVector<QVariant>{
            QStringLiteral("158"), QStringLiteral("(1,2)"), QStringLiteral("APP"),
            QStringLiteral("UserTransaction"), QStringLiteral("ACTIVE"),
            QStringLiteral("100"), QStringLiteral("UPDATE ORDERS SET STATUS = 1")});
        const auto txs = EmbeddedJvmDbaParseTransactions(DatabaseKind::Derby, txRes);
        QCOMPARE(int(txs.size()), 1);
        QCOMPARE(txs.at(0).xid, QStringLiteral("158"));
        QCOMPARE(txs.at(0).status, QStringLiteral("ACTIVE"));
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test H2");
        profile.driver = DatabaseKind::H2;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 9092;
        profile.database = QStringLiteral("demo");
        profile.user = QStringLiteral("sa");
        profile.password = QStringLiteral("HiddenDialogPassword!");

        QPointer<ui::EmbeddedJvmToolsDialog> dlg(new ui::EmbeddedJvmToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("embeddedJvmSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("embeddedJvmPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("embeddedJvmConsole"));
        auto *engineBadge = dlg->findChild<QLabel *>(QStringLiteral("embeddedJvmEngineBadge"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(engineBadge != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(engineBadge->text(), QStringLiteral("H2"));

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0: Compact preview
        dlg->switchToPage(0);
        dlg->setCompactFormValues(QStringLiteral("shutdown_defrag"));
        auto *compactBtn = dlg->findChild<QPushButton *>(QStringLiteral("embeddedJvmPreviewCompactBtn"));
        QVERIFY(compactBtn != nullptr);
        compactBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("SHUTDOWN DEFRAG;")));

        // Page 1: Locks preview
        dlg->switchToPage(1);
        auto *locksBtn = dlg->findChild<QPushButton *>(QStringLiteral("embeddedJvmPreviewLocksBtn"));
        QVERIFY(locksBtn != nullptr);
        locksBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("INFORMATION_SCHEMA.LOCKS")));

        // Page 2: Backup preview
        dlg->switchToPage(2);
        dlg->setBackupPath(QStringLiteral("/tmp/test_backup.zip"));
        auto *backupBtn = dlg->findChild<QPushButton *>(QStringLiteral("embeddedJvmPreviewBackupBtn"));
        QVERIFY(backupBtn != nullptr);
        backupBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("BACKUP TO '/tmp/test_backup.zip';")));

        // Page 3: Trace level & redacted CLI preview
        dlg->switchToPage(3);
        dlg->setTraceFormValues(QStringLiteral("file"), 2);
        auto *traceBtn = dlg->findChild<QPushButton *>(QStringLiteral("embeddedJvmPreviewTraceBtn"));
        QVERIFY(traceBtn != nullptr);
        traceBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("SET TRACE_LEVEL_FILE 2;")));

        dlg->setCliScriptPath(QStringLiteral("/tmp/init.sql"));
        auto *cliBtn = dlg->findChild<QPushButton *>(QStringLiteral("embeddedJvmPreviewCliBtn"));
        QVERIFY(cliBtn != nullptr);
        cliBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("org.h2.tools.Shell")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(!console->toPlainText().contains(QStringLiteral("HiddenDialogPassword!")));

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

QTEST_MAIN(EmbeddedJvmDbaTest)
#include "embedded_jvm_dba_test.moc"
