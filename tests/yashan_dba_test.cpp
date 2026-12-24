// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/ui_theme.hpp"
#include "quesail/yashan_dba.hpp"
#include "theme_style.hpp"
#include "yashan_tools_dialog.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class YashanDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void capabilityAndQuoting() {
        QVERIFY(YashanDbaSupports(DatabaseKind::YashanDb));
        QVERIFY(!YashanDbaSupports(DatabaseKind::Oracle));
        QVERIFY(!YashanDbaSupports(DatabaseKind::Dameng));

        QCOMPARE(YashanDbaQuoteIdentifier(QStringLiteral("APP_DATA")), QStringLiteral("\"APP_DATA\""));
        QCOMPARE(YashanDbaQuoteIdentifier(QStringLiteral("my\"ts")), QStringLiteral("\"my\"\"ts\""));
        QCOMPARE(YashanDbaQuoteLiteral(QStringLiteral("it's")), QStringLiteral("'it''s'"));

        QString norm;
        QVERIFY(YashanDbaValidateSizeSpec(QStringLiteral("512m"), &norm));
        QCOMPARE(norm, QStringLiteral("512M"));
        QVERIFY(YashanDbaValidateSizeSpec(QStringLiteral("4g"), &norm));
        QCOMPARE(norm, QStringLiteral("4G"));
        QVERIFY(YashanDbaValidateSizeSpec(QStringLiteral("256"), &norm));
        QCOMPARE(norm, QStringLiteral("256M"));
        QVERIFY(!YashanDbaValidateSizeSpec(QStringLiteral("0M")));
        QVERIFY(!YashanDbaValidateSizeSpec(QStringLiteral("10X")));
        QVERIFY(!YashanDbaValidateSizeSpec(QString{}));
    }

    void clusterStorageAndSessionSqlBuilders() {
        // Page 0: Instance, primary/standby & YAC cluster
        QVERIFY(YashanDbaBuildInstanceStatusSql().contains(QStringLiteral("FROM V$INSTANCE")));
        QVERIFY(YashanDbaBuildDatabaseStatusSql().contains(QStringLiteral("FROM V$DATABASE")));
        QVERIFY(YashanDbaBuildArchiveDestSql().contains(QStringLiteral("FROM V$ARCHIVE_DEST")));
        QVERIFY(YashanDbaBuildYacMembersSql().contains(QStringLiteral("FROM GV$INSTANCE")));
        QVERIFY(YashanDbaBuildYacClusterViewSql().contains(QStringLiteral("FROM V$YAC_MEMBER")));
        QVERIFY(YashanDbaBuildRoleCheckSql().contains(QStringLiteral("DATABASE_ROLE")));
        QCOMPARE(YashanDbaBuildSwitchoverPreviewSql(true, true),
                 QStringLiteral("ALTER DATABASE SWITCHOVER TO PRIMARY VERIFY;"));
        QVERIFY(YashanDbaBuildSwitchoverPreviewSql(false, false)
                    .contains(QStringLiteral("ALTER DATABASE SWITCHOVER TO STANDBY;")));

        // Page 1: Tablespaces, datafiles & archive logs
        QVERIFY(YashanDbaBuildTablespacesSql().contains(QStringLiteral("FROM DBA_TABLESPACES")));
        QVERIFY(YashanDbaBuildDatafilesSql(QStringLiteral("USERS"))
                    .contains(QStringLiteral("WHERE TABLESPACE_NAME = 'USERS'")));
        QVERIFY(YashanDbaBuildArchivedLogsSql(999).contains(QStringLiteral("FETCH FIRST 500 ROWS ONLY")));
        QVERIFY(YashanDbaBuildArchivedLogsSql(0).contains(QStringLiteral("FETCH FIRST 1 ROWS ONLY")));

        YashanDbaCreateTablespaceOptions tsOpts;
        tsOpts.name = QStringLiteral("APP_DATA");
        tsOpts.datafilePath = QStringLiteral("/data/yasdb/app01.dbf");
        tsOpts.sizeSpec = QStringLiteral("512m");
        tsOpts.autoExtend = true;
        tsOpts.nextSizeSpec = QStringLiteral("128m");
        tsOpts.maxSizeSpec = QStringLiteral("32g");
        tsOpts.extentManagement = QStringLiteral("LOCAL");
        tsOpts.uniformSizeSpec = QStringLiteral("4m");
        const QString createTsSql = YashanDbaBuildCreateTablespaceSql(tsOpts);
        QCOMPARE(createTsSql,
                 QStringLiteral("CREATE TABLESPACE \"APP_DATA\" DATAFILE '/data/yasdb/app01.dbf' "
                                "SIZE 512M AUTOEXTEND ON NEXT 128M MAXSIZE 32G "
                                "EXTENT MANAGEMENT LOCAL UNIFORM SIZE 4M;"));

        YashanDbaAddDatafileOptions addOpts;
        addOpts.tablespaceName = QStringLiteral("APP_DATA");
        addOpts.datafilePath = QStringLiteral("/data/yasdb/app02.dbf");
        addOpts.sizeSpec = QStringLiteral("1g");
        addOpts.autoExtend = false;
        QCOMPARE(YashanDbaBuildAddDatafileSql(addOpts),
                 QStringLiteral("ALTER TABLESPACE \"APP_DATA\" ADD DATAFILE '/data/yasdb/app02.dbf' "
                                "SIZE 1G AUTOEXTEND OFF;"));

        YashanDbaResizeDatafileOptions resizeOpts;
        resizeOpts.datafilePath = QStringLiteral("/data/yasdb/app01.dbf");
        resizeOpts.newSizeSpec = QStringLiteral("2g");
        QCOMPARE(YashanDbaBuildResizeDatafileSql(resizeOpts),
                 QStringLiteral("ALTER DATABASE DATAFILE '/data/yasdb/app01.dbf' RESIZE 2G;"));

        QCOMPARE(YashanDbaBuildSwitchLogfileSql(), QStringLiteral("ALTER SYSTEM SWITCH LOGFILE;"));
        QCOMPARE(YashanDbaBuildCheckpointSql(), QStringLiteral("ALTER SYSTEM CHECKPOINT;"));
        QCOMPARE(YashanDbaBuildPurgeArchivelogSql(QStringLiteral("2026-12-01 00:00:00")),
                 QStringLiteral("DELETE ARCHIVELOG UNTIL TIME '2026-12-01 00:00:00';"));

        // Page 2: Sessions, locks, slow SQL & kill
        QVERIFY(YashanDbaBuildSessionsSql(true, 100).contains(QStringLiteral("STATUS = 'ACTIVE'")));
        QVERIFY(!YashanDbaBuildSessionsSql(false, 100).contains(QStringLiteral("STATUS = 'ACTIVE'")));
        QVERIFY(YashanDbaBuildLockWaitsSql(50).contains(QStringLiteral("FROM V$LOCK")));
        QVERIFY(YashanDbaBuildSlowSqlAreaSql(250, 30).contains(QStringLiteral("ELAPSED_TIME >= 250000")));
        QVERIFY(YashanDbaBuildSqlDetailSql(QStringLiteral("abc_123-xyz"))
                    .contains(QStringLiteral("WHERE SQL_ID = 'abc_123-xyz'")));
        QCOMPARE(YashanDbaBuildKillSessionSql(42, 109, true),
                 QStringLiteral("ALTER SYSTEM KILL SESSION '42,109' IMMEDIATE;"));
        QCOMPARE(YashanDbaBuildKillSessionSql(42, 109, false),
                 QStringLiteral("ALTER SYSTEM KILL SESSION '42,109';"));
    }

    void validationRejectsInvalidInputs() {
        QVERIFY_EXCEPTION_THROWN(YashanDbaQuoteIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(YashanDbaQuoteIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(YashanDbaQuoteIdentifier(QString(65, QLatin1Char('a'))), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(YashanDbaQuoteLiteral(QStringLiteral("bad\x01x")), std::runtime_error);

        YashanDbaCreateTablespaceOptions badTs;
        badTs.name = QStringLiteral("TS1");
        badTs.datafilePath = QStringLiteral("/tmp/ts1.dbf");
        badTs.sizeSpec = QStringLiteral("0M");
        QVERIFY_EXCEPTION_THROWN(YashanDbaBuildCreateTablespaceSql(badTs), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(YashanDbaBuildPurgeArchivelogSql(QStringLiteral("bad-time")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(YashanDbaBuildSqlDetailSql(QStringLiteral("1'; DROP TABLE t;--")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(YashanDbaBuildKillSessionSql(0, 10, true), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(YashanDbaBuildKillSessionSql(10, -1, true), std::runtime_error);

        YashanDbaYasrmanOptions badPort;
        badPort.backupPath = QStringLiteral("/backup/full");
        badPort.port = 70000;
        QVERIFY_EXCEPTION_THROWN(YashanDbaBuildYasrmanCommand(badPort), std::runtime_error);

        YashanDbaYasrmanOptions badComp;
        badComp.backupPath = QStringLiteral("/backup/full");
        badComp.compression = QStringLiteral("INVALID");
        QVERIFY_EXCEPTION_THROWN(YashanDbaBuildYasrmanCommand(badComp), std::runtime_error);
    }

    void yasrmanCliBuilderAndSecretRedaction() {
        YashanDbaYasrmanOptions opts;
        opts.action = YashanDbaYasrmanAction::FullBackup;
        opts.host = QStringLiteral("10.0.0.5");
        opts.port = 1688;
        opts.user = QStringLiteral("sys");
        opts.backupPath = QStringLiteral("/backup/full_20261224");
        opts.catalogPath = QStringLiteral("/backup/catalog");
        opts.tag = QStringLiteral("daily_full");
        opts.parallel = 8;
        opts.compression = QStringLiteral("ZSTD");
        opts.includePasswordPlaceholder = true;

        const QString cmd = YashanDbaBuildYasrmanCommand(opts);
        QVERIFY(cmd.contains(QStringLiteral("yasrman sys/<PASSWORD>@10.0.0.5:1688")));
        QString unescaped = cmd;
        unescaped.replace(QStringLiteral("'\\''"), QStringLiteral("'"));
        QVERIFY(unescaped.contains(QStringLiteral("BACKUP DATABASE FULL FORMAT '/backup/full_20261224'")));
        QVERIFY(unescaped.contains(QStringLiteral("PARALLELISM 8")));
        QVERIFY(unescaped.contains(QStringLiteral("COMPRESSION ALGORITHM ZSTD")));
        QVERIFY(unescaped.contains(QStringLiteral("TAG 'daily_full'")));
        QVERIFY(cmd.contains(QStringLiteral("-D /backup/catalog")));

        // Incremental & PITR recover
        opts.action = YashanDbaYasrmanAction::IncrementalBackup;
        opts.incrementalLevel = 1;
        QVERIFY(YashanDbaBuildYasrmanCommand(opts).contains(QStringLiteral("INCREMENTAL LEVEL 1")));

        opts.action = YashanDbaYasrmanAction::RecoverDatabase;
        opts.untilTime = QStringLiteral("2026-12-24 12:00:00");
        QString recoverUnescaped = YashanDbaBuildYasrmanCommand(opts);
        recoverUnescaped.replace(QStringLiteral("'\\''"), QStringLiteral("'"));
        QVERIFY(recoverUnescaped.contains(QStringLiteral("UNTIL TIME '2026-12-24 12:00:00'")));

        // Strict secret redaction tests
        const QString rawInline = QStringLiteral("yasrman sys/S3cr3t!@10.0.0.5:1688 -c 'LIST BACKUP;'");
        const QString redInline = YashanDbaRedactCliSecrets(rawInline);
        QVERIFY(!redInline.contains(QStringLiteral("S3cr3t!")));
        QVERIFY(redInline.contains(QStringLiteral("yasrman sys/<PASSWORD>@10.0.0.5:1688")));

        // Idempotent: already-redacted placeholder stays intact
        QCOMPARE(YashanDbaRedactCliSecrets(redInline), redInline);

        // Preserve uppercase -P port flag and don't mangle --password=
        const QString rawFlags = QStringLiteral("yasrman -P 1688 -p mysecret --password=topsecret PASSWORD=abc");
        const QString redFlags = YashanDbaRedactCliSecrets(rawFlags);
        QVERIFY(redFlags.contains(QStringLiteral("-P 1688")));
        QVERIFY(!redFlags.contains(QStringLiteral("mysecret")));
        QVERIFY(!redFlags.contains(QStringLiteral("topsecret")));
        QVERIFY(!redFlags.contains(QStringLiteral("=abc")));
        QVERIFY(redFlags.contains(QStringLiteral("-p <PASSWORD>")));
        QVERIFY(redFlags.contains(QStringLiteral("--password='<PASSWORD>'")));
        QVERIFY(redFlags.contains(QStringLiteral("PASSWORD='<PASSWORD>'")));
    }

    void queryParsersAndRpoChecklist() {
        // Instance
        QueryResult instRes;
        instRes.columns = QStringList{
            QStringLiteral("INSTANCE_NAME"), QStringLiteral("HOST_NAME"), QStringLiteral("VERSION"),
            QStringLiteral("STARTUP_TIME"), QStringLiteral("STATUS"), QStringLiteral("DATABASE_STATUS"),
            QStringLiteral("INSTANCE_ROLE"), QStringLiteral("ARCHIVER")};
        instRes.rows.append(QVector<QVariant>{
            QStringLiteral("yasdb1"), QStringLiteral("node1"), QStringLiteral("23.2.1"),
            QStringLiteral("2026-12-01 08:00:00"), QStringLiteral("OPEN"), QStringLiteral("ACTIVE"),
            QStringLiteral("PRIMARY_INSTANCE"), QStringLiteral("STARTED")});
        const auto insts = YashanDbaParseInstanceInfo(instRes);
        QCOMPARE(int(insts.size()), 1);
        QCOMPARE(insts.at(0).instanceName, QStringLiteral("yasdb1"));
        QCOMPARE(insts.at(0).status, QStringLiteral("OPEN"));

        // Database
        QueryResult dbRes;
        dbRes.columns = QStringList{
            QStringLiteral("NAME"), QStringLiteral("DBID"), QStringLiteral("OPEN_MODE"),
            QStringLiteral("DATABASE_ROLE"), QStringLiteral("PROTECTION_MODE"),
            QStringLiteral("SWITCHOVER_STATUS"), QStringLiteral("LOG_MODE")};
        dbRes.rows.append(QVector<QVariant>{
            QStringLiteral("yasdb"), QStringLiteral("1001"), QStringLiteral("READ WRITE"),
            QStringLiteral("PRIMARY"), QStringLiteral("MAXIMUM AVAILABILITY"),
            QStringLiteral("TO STANDBY"), QStringLiteral("ARCHIVELOG")});
        const auto dbs = YashanDbaParseDatabaseInfo(dbRes);
        QCOMPARE(int(dbs.size()), 1);
        QCOMPARE(dbs.at(0).databaseRole, QStringLiteral("PRIMARY"));

        // Archive dest
        QueryResult adRes;
        adRes.columns = QStringList{
            QStringLiteral("DEST_ID"), QStringLiteral("DEST_NAME"), QStringLiteral("STATUS"),
            QStringLiteral("TARGET"), QStringLiteral("DESTINATION"), QStringLiteral("APPLIED_SEQ#"),
            QStringLiteral("SYNC_STATUS"), QStringLiteral("ERROR")};
        adRes.rows.append(QVector<QVariant>{
            2, QStringLiteral("LOG_ARCHIVE_DEST_2"), QStringLiteral("VALID"),
            QStringLiteral("STANDBY"), QStringLiteral("10.0.0.6:1689"), 512,
            QStringLiteral("SYNC"), QString{}});
        const auto dests = YashanDbaParseArchiveDests(adRes);
        QCOMPARE(int(dests.size()), 1);
        QCOMPARE(dests.at(0).appliedSeq, qint64(512));

        // YAC node
        QueryResult yacRes;
        yacRes.columns = QStringList{
            QStringLiteral("INST_ID"), QStringLiteral("INSTANCE_NAME"), QStringLiteral("HOST_NAME"),
            QStringLiteral("NODE_ROLE"), QStringLiteral("STATUS"), QStringLiteral("VOTING_STATUS")};
        yacRes.rows.append(QVector<QVariant>{
            1, QStringLiteral("yasdb_n1"), QStringLiteral("yac1"),
            QStringLiteral("MASTER"), QStringLiteral("ONLINE"), QStringLiteral("HEALTHY")});
        const auto nodes = YashanDbaParseYacNodes(yacRes);
        QCOMPARE(int(nodes.size()), 1);
        QCOMPARE(nodes.at(0).nodeRole, QStringLiteral("MASTER"));

        // Tablespaces, datafiles, archived logs
        QueryResult tsRes;
        tsRes.columns = QStringList{
            QStringLiteral("TABLESPACE_NAME"), QStringLiteral("CONTENTS"), QStringLiteral("STATUS"),
            QStringLiteral("BLOCK_SIZE"), QStringLiteral("TOTAL_BYTES"), QStringLiteral("USER_BYTES")};
        tsRes.rows.append(QVector<QVariant>{
            QStringLiteral("USERS"), QStringLiteral("PERMANENT"), QStringLiteral("ONLINE"),
            8192, 1024LL * 1024 * 512, 1024LL * 1024 * 128});
        const auto tss = YashanDbaParseTablespaces(tsRes);
        QCOMPARE(int(tss.size()), 1);
        QCOMPARE(tss.at(0).freeBytes, 1024LL * 1024 * 384);

        QueryResult dfRes;
        dfRes.columns = QStringList{
            QStringLiteral("FILE_ID"), QStringLiteral("TABLESPACE_NAME"), QStringLiteral("FILE_NAME"),
            QStringLiteral("STATUS"), QStringLiteral("BYTES"), QStringLiteral("AUTOEXTENSIBLE")};
        dfRes.rows.append(QVector<QVariant>{
            4, QStringLiteral("USERS"), QStringLiteral("/data/users01.dbf"),
            QStringLiteral("AVAILABLE"), 1024LL * 1024 * 512, QStringLiteral("YES")});
        const auto dfs = YashanDbaParseDatafiles(dfRes);
        QCOMPARE(int(dfs.size()), 1);
        QCOMPARE(dfs.at(0).fileId, qint64(4));

        QueryResult logRes;
        logRes.columns = QStringList{
            QStringLiteral("SEQUENCE#"), QStringLiteral("THREAD#"), QStringLiteral("DEST_ID"),
            QStringLiteral("NAME"), QStringLiteral("APPLIED"), QStringLiteral("DELETED")};
        logRes.rows.append(QVector<QVariant>{
            512, 1, 1, QStringLiteral("/arch/arch_512.arc"), QStringLiteral("YES"), QStringLiteral("NO")});
        const auto logs = YashanDbaParseArchivedLogs(logRes);
        QCOMPARE(int(logs.size()), 1);
        QCOMPARE(logs.at(0).sequence, qint64(512));

        // Sessions, locks, slow SQL
        QueryResult sRes;
        sRes.columns = QStringList{
            QStringLiteral("SID"), QStringLiteral("SERIAL#"), QStringLiteral("USERNAME"),
            QStringLiteral("STATUS"), QStringLiteral("SECONDS_IN_WAIT"), QStringLiteral("SQL_ID")};
        sRes.rows.append(QVector<QVariant>{
            42, 109, QStringLiteral("APP"), QStringLiteral("ACTIVE"), 15, QStringLiteral("sql001")});
        const auto sess = YashanDbaParseSessions(sRes);
        QCOMPARE(int(sess.size()), 1);
        QCOMPARE(sess.at(0).sid, qint64(42));

        QueryResult lRes;
        lRes.columns = QStringList{
            QStringLiteral("WAITING_SID"), QStringLiteral("BLOCKING_SID"),
            QStringLiteral("LOCK_TYPE"), QStringLiteral("LOCK_MODE"), QStringLiteral("REQUEST_MODE")};
        lRes.rows.append(QVector<QVariant>{42, 18, QStringLiteral("TX"), QStringLiteral("0"), QStringLiteral("6")});
        const auto locks = YashanDbaParseLockWaits(lRes);
        QCOMPARE(int(locks.size()), 1);
        QCOMPARE(locks.at(0).blockingSid, qint64(18));

        QueryResult sqRes;
        sqRes.columns = QStringList{
            QStringLiteral("SQL_ID"), QStringLiteral("PARSING_SCHEMA_NAME"),
            QStringLiteral("EXECUTIONS"), QStringLiteral("ELAPSED_MS"), QStringLiteral("SQL_TEXT")};
        sqRes.rows.append(QVector<QVariant>{
            QStringLiteral("sql001"), QStringLiteral("APP"), 12, 850, QStringLiteral("SELECT * FROM ORDERS")});
        const auto slow = YashanDbaParseSlowSql(sqRes);
        QCOMPARE(int(slow.size()), 1);
        QCOMPARE(slow.at(0).elapsedMs, qint64(850));

        // RPO checklist
        const auto checklist = YashanDbaEvaluateRpoChecklist(dbs.at(0), dests, logs, 14);
        QCOMPARE(int(checklist.size()), 4);
        for (int i = 0; i < int(checklist.size()); ++i)
            QCOMPARE(checklist.at(i).status, QStringLiteral("PASS"));
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test YashanDB");
        profile.driver = DatabaseKind::YashanDb;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 1688;
        profile.user = QStringLiteral("sys");
        profile.database = QStringLiteral("yasdb");

        QPointer<ui::YashanToolsDialog> dlg(new ui::YashanToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("yashanSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("yashanPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("yashanConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(pages->count(), 4);
        QVERIFY(sidebar->width() >= 212);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0 preview
        dlg->switchToPage(0);
        auto *previewInstBtn = dlg->findChild<QPushButton *>(QStringLiteral("yashanPreviewInstanceBtn"));
        QVERIFY(previewInstBtn != nullptr);
        previewInstBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("FROM V$INSTANCE")));

        auto *previewSwBtn = dlg->findChild<QPushButton *>(QStringLiteral("yashanPreviewSwitchoverBtn"));
        QVERIFY(previewSwBtn != nullptr);
        previewSwBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("ALTER DATABASE SWITCHOVER TO PRIMARY VERIFY;")));

        // Page 1 preview
        dlg->switchToPage(1);
        dlg->setCreateTablespaceFormValues(QStringLiteral("BIZ_TS"),
                                           QStringLiteral("/data/yasdb/biz01.dbf"),
                                           QStringLiteral("1g"));
        auto *previewTsBtn = dlg->findChild<QPushButton *>(QStringLiteral("yashanPreviewCreateTsBtn"));
        QVERIFY(previewTsBtn != nullptr);
        previewTsBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("CREATE TABLESPACE \"BIZ_TS\"")));

        // Page 2 preview
        dlg->switchToPage(2);
        dlg->setKillSessionFormValues(55, 88, true);
        auto *previewKillBtn = dlg->findChild<QPushButton *>(QStringLiteral("yashanPreviewKillBtn"));
        QVERIFY(previewKillBtn != nullptr);
        previewKillBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("ALTER SYSTEM KILL SESSION '55,88' IMMEDIATE;")));

        // Page 3 yasrman preview & RPO checklist table
        dlg->switchToPage(3);
        dlg->setYasrmanFormValues(YashanDbaYasrmanAction::FullBackup,
                                  QStringLiteral("/backup/yashan/full"),
                                  QStringLiteral("/backup/yashan/cat"),
                                  QStringLiteral("nightly"),
                                  4,
                                  QStringLiteral("LZ4"),
                                  14);
        auto *previewRmanBtn = dlg->findChild<QPushButton *>(QStringLiteral("yashanPreviewYasrmanBtn"));
        QVERIFY(previewRmanBtn != nullptr);
        previewRmanBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("yasrman sys/<PASSWORD>@127.0.0.1:1688")));

        auto *rpoTable = dlg->findChild<QTableWidget *>(QStringLiteral("yashanRpoChecklistTable"));
        QVERIFY(rpoTable != nullptr);
        QCOMPARE(rpoTable->rowCount(), 4);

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

QTEST_MAIN(YashanDbaTest)
#include "yashan_dba_test.moc"
