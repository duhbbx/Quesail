// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dameng_tools_dialog.hpp"
#include "theme_style.hpp"

#include "quesail/dameng_dba.hpp"
#include "quesail/ui_theme.hpp"

#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>

#include <functional>
#include <stdexcept>

using namespace quesail;

namespace {

bool throwsRuntimeError(const std::function<void()> &fn) {
    try {
        fn();
        return false;
    } catch (const std::runtime_error &) {
        return true;
    }
}

} // namespace

class DamengDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void roleClassificationAndLabels() {
        QCOMPARE(classifyDamengSecurityRole(QStringLiteral("SYSDBA"), {}), DamengSecurityRole::SysDba);
        QCOMPARE(classifyDamengSecurityRole(QStringLiteral("syssso"), {}), DamengSecurityRole::SysSso);
        QCOMPARE(classifyDamengSecurityRole(QStringLiteral("SysAuditor"), {}), DamengSecurityRole::SysAuditor);

        QCOMPARE(classifyDamengSecurityRole(QStringLiteral("SEC_ADMIN"), QStringList{QStringLiteral("SSO")}),
                 DamengSecurityRole::SysSso);
        QCOMPARE(classifyDamengSecurityRole(QStringLiteral("AUD_ADMIN"), QStringList{QStringLiteral("AUDITOR")}),
                 DamengSecurityRole::SysAuditor);
        QCOMPARE(classifyDamengSecurityRole(QStringLiteral("OPS_ADMIN"), QStringList{QStringLiteral("DBA")}),
                 DamengSecurityRole::SysDba);
        QCOMPARE(classifyDamengSecurityRole(QStringLiteral("APP_USER"), QStringList{QStringLiteral("RESOURCE")}),
                 DamengSecurityRole::NormalUser);
        QCOMPARE(classifyDamengSecurityRole(QString{}, QStringList{}), DamengSecurityRole::Unknown);

        QVERIFY(damengSecurityRoleLabel(DamengSecurityRole::SysDba).contains(QStringLiteral("SYSDBA")));
        QVERIFY(damengSecurityRoleLabel(DamengSecurityRole::SysSso).contains(QStringLiteral("SYSSSO")));
        QVERIFY(damengSecurityRoleLabel(DamengSecurityRole::SysAuditor).contains(QStringLiteral("SYSAUDITOR")));
        QVERIFY(!damengSecurityRoleLabel(DamengSecurityRole::NormalUser).isEmpty());
    }

    void securitySqlBuildersAndValidation() {
        QVERIFY(buildDamengSessionRolesSql().contains(QStringLiteral("SESSION_ROLES")));
        QVERIFY(buildDamengUsersSecuritySql().contains(QStringLiteral("DBA_USERS")));
        QVERIFY(buildDamengProfilesSql().contains(QStringLiteral("DBA_PROFILES")));

        DamengProfilePolicy policy;
        policy.name = QStringLiteral("SEC_POLICY_1");
        policy.failedLoginAttempts = 5;
        policy.passwordLifeTime = 90;
        policy.passwordReuseTime = 30;
        policy.passwordLockTime = 15;
        policy.sessionPerUser = 0;

        const QString createSql = buildDamengCreateProfileSql(policy);
        QVERIFY(createSql.contains(QStringLiteral("CREATE PROFILE \"SEC_POLICY_1\" LIMIT")));
        QVERIFY(createSql.contains(QStringLiteral("FAILED_LOGIN_ATTEMPTS 5")));
        QVERIFY(createSql.contains(QStringLiteral("PASSWORD_LIFE_TIME 90")));
        QVERIFY(createSql.contains(QStringLiteral("PASSWORD_REUSE_TIME 30")));
        QVERIFY(createSql.contains(QStringLiteral("PASSWORD_LOCK_TIME 15")));
        QVERIFY(createSql.contains(QStringLiteral("SESSION_PER_USER UNLIMITED")));

        const QString alterSql = buildDamengAlterUserLimitSql(QStringLiteral("APP_USER"), policy);
        QVERIFY(alterSql.contains(QStringLiteral("ALTER USER \"APP_USER\" LIMIT")));

        DamengProfilePolicy badName = policy;
        badName.name = QStringLiteral("BAD;DROP TABLE X");
        QVERIFY(throwsRuntimeError([&] { buildDamengCreateProfileSql(badName); }));
        QVERIFY(throwsRuntimeError([&] { buildDamengAlterUserLimitSql(QString{}, policy); }));

        DamengProfilePolicy badBounds = policy;
        badBounds.failedLoginAttempts = 5000;
        QVERIFY(throwsRuntimeError([&] { buildDamengCreateProfileSql(badBounds); }));

        badBounds = policy;
        badBounds.passwordLifeTime = -1;
        QVERIFY(throwsRuntimeError([&] { buildDamengCreateProfileSql(badBounds); }));
    }

    void enterpriseObjectSqlBuildersAndValidation() {
        QVERIFY(buildDamengDbLinksSql().contains(QStringLiteral("DBA_DB_LINKS")));
        const QString filteredLinks = buildDamengDbLinksSql(QStringLiteral("APP'OWNER"));
        QVERIFY(filteredLinks.contains(QStringLiteral("WHERE OWNER = 'APP''OWNER'")));

        const QString createLink = buildDamengCreateDbLinkSql(
            QStringLiteral("REMOTE_LINK"), QStringLiteral("R_USER"), QStringLiteral("10.0.0.8:5236"), true);
        QVERIFY(createLink.contains(QStringLiteral("CREATE PUBLIC LINK \"REMOTE_LINK\"")));
        QVERIFY(createLink.contains(QStringLiteral("WITH \"R_USER\"")));
        QVERIFY(createLink.contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(createLink.contains(QStringLiteral("10.0.0.8:5236")));

        QCOMPARE(buildDamengDropDbLinkSql(QStringLiteral("REMOTE_LINK"), true),
                 QStringLiteral("DROP PUBLIC LINK \"REMOTE_LINK\""));
        QCOMPARE(buildDamengDropDbLinkSql(QStringLiteral("PRIV_LINK"), false),
                 QStringLiteral("DROP LINK \"PRIV_LINK\""));

        QVERIFY(throwsRuntimeError([&] {
            buildDamengCreateDbLinkSql(QStringLiteral("1INVALID"), QStringLiteral("U"), QStringLiteral("host"));
        }));
        QVERIFY(throwsRuntimeError([&] {
            buildDamengCreateDbLinkSql(QStringLiteral("OK"), QStringLiteral("U"), QStringLiteral("host;bad"));
        }));

        QVERIFY(buildDamengDirectoriesSql().contains(QStringLiteral("DBA_DIRECTORIES")));
        const QString createDir = buildDamengCreateDirectorySql(QStringLiteral("DM_DUMP"), QStringLiteral("/dm/dump'a"));
        QCOMPARE(createDir, QStringLiteral("CREATE OR REPLACE DIRECTORY \"DM_DUMP\" AS '/dm/dump''a'"));
        QCOMPARE(buildDamengDropDirectorySql(QStringLiteral("DM_DUMP")),
                 QStringLiteral("DROP DIRECTORY \"DM_DUMP\""));
        QVERIFY(throwsRuntimeError([&] { buildDamengCreateDirectorySql(QStringLiteral("DM_DUMP"), QString{}); }));

        QVERIFY(buildDamengExternalTablesSql().contains(QStringLiteral("DBA_EXTERNAL_TABLES")));
        QVERIFY(buildDamengExternalTablesSql(QStringLiteral("DW")).contains(QStringLiteral("WHERE OWNER = 'DW'")));
    }

    void backupAndLogicalCommandBuilders() {
        QCOMPARE(buildDamengArchiveModeSql(), QStringLiteral("SELECT ARCH_MODE, STATUS$ FROM V$DATABASE"));

        DamengBackupOptions fullOpt;
        fullOpt.backupSetDir = QStringLiteral("/dmdata/bak/full_01");
        fullOpt.full = true;
        fullOpt.compressLevel = 3;
        fullOpt.parallel = 4;
        fullOpt.withArchiveLog = true;
        fullOpt.verifyCheck = true;
        const QString fullSql = buildDamengHotBackupSql(fullOpt);
        QVERIFY(fullSql.contains(QStringLiteral("BACKUP DATABASE FULL")));
        QVERIFY(fullSql.contains(QStringLiteral("BACKUPSET '/dmdata/bak/full_01'")));
        QVERIFY(fullSql.contains(QStringLiteral("COMPRESSED LEVEL 3")));
        QVERIFY(fullSql.contains(QStringLiteral("PARALLEL 4")));
        QVERIFY(fullSql.contains(QStringLiteral("BACKUP ARCHIVE LOG ALL")));
        QVERIFY(fullSql.contains(QStringLiteral("SF_BAKSET_CHECK('DISK', '/dmdata/bak/full_01')")));

        DamengBackupOptions incOpt = fullOpt;
        incOpt.full = false;
        incOpt.baseBackupSetDir = QStringLiteral("/dmdata/bak/full_01");
        incOpt.backupSetDir = QStringLiteral("/dmdata/bak/inc_01");
        incOpt.withArchiveLog = false;
        incOpt.verifyCheck = false;
        const QString incSql = buildDamengHotBackupSql(incOpt);
        QVERIFY(incSql.contains(QStringLiteral("BACKUP DATABASE INCREMENTAL")));
        QVERIFY(incSql.contains(QStringLiteral("BASE ON BACKUPSET '/dmdata/bak/full_01'")));
        QVERIFY(!incSql.contains(QStringLiteral("SF_BAKSET_CHECK")));

        DamengBackupOptions badBak = fullOpt;
        badBak.compressLevel = 12;
        QVERIFY(throwsRuntimeError([&] { buildDamengHotBackupSql(badBak); }));
        badBak = fullOpt;
        badBak.parallel = 0;
        QVERIFY(throwsRuntimeError([&] { buildDamengHotBackupSql(badBak); }));

        DamengLogicalExportOptions expOpt;
        expOpt.host = QStringLiteral("10.0.0.2");
        expOpt.port = 5236;
        expOpt.user = QStringLiteral("SYSDBA");
        expOpt.directory = QStringLiteral("/dm/dump");
        expOpt.dumpFile = QStringLiteral("app.dmp");
        expOpt.logFile = QStringLiteral("app.log");
        expOpt.schemas = QStringLiteral("APP, REPORT");
        expOpt.tables = QStringLiteral("APP.ORDERS");
        expOpt.withData = false;
        expOpt.parallel = true;
        expOpt.parallelThreads = 4;

        const QString dexpCmd = buildDamengDexpCommand(expOpt);
        QVERIFY(dexpCmd.startsWith(QStringLiteral("dexp ")));
        QVERIFY(dexpCmd.contains(QStringLiteral("USERID=SYSDBA/\"<PASSWORD>\"@10.0.0.2:5236")));
        QVERIFY(dexpCmd.contains(QStringLiteral("DIRECTORY=/dm/dump")));
        QVERIFY(dexpCmd.contains(QStringLiteral("FILE=app.dmp")));
        QVERIFY(dexpCmd.contains(QStringLiteral("LOG=app.log")));
        QVERIFY(dexpCmd.contains(QStringLiteral("SCHEMAS=(APP,REPORT)")));
        QVERIFY(dexpCmd.contains(QStringLiteral("TABLES=(APP.ORDERS)")));
        QVERIFY(dexpCmd.contains(QStringLiteral("ROWS=N")));
        QVERIFY(dexpCmd.contains(QStringLiteral("PARALLEL=4")));

        const QString dimpCmd = buildDamengDimpCommand(expOpt);
        QVERIFY(dimpCmd.startsWith(QStringLiteral("dimp ")));
        QVERIFY(dimpCmd.contains(QStringLiteral("\"<PASSWORD>\"")));

        DamengLogicalExportOptions badExp = expOpt;
        badExp.port = 99999;
        QVERIFY(throwsRuntimeError([&] { buildDamengDexpCommand(badExp); }));
        badExp = expOpt;
        badExp.dumpFile.clear();
        QVERIFY(throwsRuntimeError([&] { buildDamengDimpCommand(badExp); }));
    }

    void diagnosticSqlAndParsers() {
        // Users security parser
        QueryResult usersRes;
        usersRes.columns = QStringList{
            QStringLiteral("USERNAME"),
            QStringLiteral("ACCOUNT_STATUS"),
            QStringLiteral("DEFAULT_TABLESPACE"),
            QStringLiteral("PROFILE"),
            QStringLiteral("ROLES_SUMMARY"),
            QStringLiteral("FAILED_LOGIN_ATTEMPTS"),
            QStringLiteral("PASSWORD_LIFE_TIME")
        };
        usersRes.rows.append(QVector<QVariant>{
            QStringLiteral("SYSDBA"), QStringLiteral("OPEN"), QStringLiteral("MAIN"),
            QStringLiteral("DEFAULT"), QStringLiteral("DBA, PUBLIC"), 5, 90
        });
        const auto users = parseDamengUsersSecurity(usersRes);
        QCOMPARE(int(users.size()), 1);
        QCOMPARE(users.at(0).username, QStringLiteral("SYSDBA"));
        QCOMPARE(users.at(0).failedLoginAttempts, 5);
        QCOMPARE(users.at(0).passwordLifeTime, 90);

        // DB Links parser
        QueryResult linkRes;
        linkRes.columns = QStringList{
            QStringLiteral("OWNER"), QStringLiteral("DB_LINK"), QStringLiteral("USERNAME"),
            QStringLiteral("HOST"), QStringLiteral("CREATED")
        };
        linkRes.rows.append(QVector<QVariant>{
            QStringLiteral("PUBLIC"), QStringLiteral("LK_FIN"), QStringLiteral("FIN_RO"),
            QStringLiteral("10.0.0.5:5236"), QStringLiteral("2026-01-01 10:00:00")
        });
        const auto links = parseDamengDbLinks(linkRes);
        QCOMPARE(int(links.size()), 1);
        QCOMPARE(links.at(0).name, QStringLiteral("LK_FIN"));
        QCOMPARE(links.at(0).host, QStringLiteral("10.0.0.5:5236"));

        // Directories parser
        QueryResult dirRes;
        dirRes.columns = QStringList{
            QStringLiteral("OWNER"), QStringLiteral("DIRECTORY_NAME"), QStringLiteral("DIRECTORY_PATH")
        };
        dirRes.rows.append(QVector<QVariant>{
            QStringLiteral("SYS"), QStringLiteral("DM_DUMP"), QStringLiteral("/dmdata/dump")
        });
        const auto dirs = parseDamengDirectories(dirRes);
        QCOMPARE(int(dirs.size()), 1);
        QCOMPARE(dirs.at(0).path, QStringLiteral("/dmdata/dump"));

        // External tables parser
        QueryResult extRes;
        extRes.columns = QStringList{
            QStringLiteral("OWNER"), QStringLiteral("TABLE_NAME"), QStringLiteral("TYPE_NAME"),
            QStringLiteral("LOCATION"), QStringLiteral("DEFAULT_DIRECTORY_NAME")
        };
        extRes.rows.append(QVector<QVariant>{
            QStringLiteral("APP"), QStringLiteral("EXT_LOG"), QStringLiteral("TEXT"),
            QStringLiteral("app.csv"), QStringLiteral("DM_DUMP")
        });
        const auto exts = parseDamengExternalTables(extRes);
        QCOMPARE(int(exts.size()), 1);
        QCOMPARE(exts.at(0).tableName, QStringLiteral("EXT_LOG"));
        QCOMPARE(exts.at(0).defaultDirectory, QStringLiteral("DM_DUMP"));

        // Cluster status parser
        QVERIFY(buildDamengClusterStatusSql().contains(QStringLiteral("V$INSTANCE")));
        QueryResult clusterRes;
        clusterRes.columns = QStringList{
            QStringLiteral("INSTANCE_NAME"), QStringLiteral("STATUS$"), QStringLiteral("MODE$"),
            QStringLiteral("HOST_NAME"), QStringLiteral("ARCH_STATUS"), QStringLiteral("RLOG_LSN")
        };
        clusterRes.rows.append(QVector<QVariant>{
            QStringLiteral("GRP1_RT_01"), QStringLiteral("OPEN"), QStringLiteral("PRIMARY"),
            QStringLiteral("dm-node-1"), QStringLiteral("VALID"), QStringLiteral("123456")
        });
        const auto nodes = parseDamengClusterStatus(clusterRes);
        QCOMPARE(int(nodes.size()), 1);
        QCOMPARE(nodes.at(0).mode, QStringLiteral("PRIMARY"));
        QCOMPARE(nodes.at(0).rlogLsn, QStringLiteral("123456"));

        // TRXWAIT parser
        QVERIFY(buildDamengTrxWaitSql().contains(QStringLiteral("V$TRXWAIT")));
        QueryResult waitRes;
        waitRes.columns = QStringList{
            QStringLiteral("WAITING_TRX_ID"), QStringLiteral("BLOCKING_TRX_ID"),
            QStringLiteral("WAITING_SESSION"), QStringLiteral("BLOCKING_SESSION"),
            QStringLiteral("WAIT_TIME_MS"), QStringLiteral("SQL_TEXT")
        };
        waitRes.rows.append(QVector<QVariant>{
            QStringLiteral("1001"), QStringLiteral("1000"),
            QStringLiteral("S1"), QStringLiteral("S2"), 4200, QStringLiteral("UPDATE T SET A=1")
        });
        const auto waits = parseDamengTrxWait(waitRes);
        QCOMPARE(int(waits.size()), 1);
        QCOMPARE(waits.at(0).waitTimeMs, qint64(4200));

        // SQL history builder & parser
        const QString histSql = buildDamengSqlHistorySql(25, 250);
        QVERIFY(histSql.contains(QStringLiteral("TOP 25")));
        QVERIFY(histSql.contains(QStringLiteral("EXEC_TIME >= 250")));
        QueryResult histRes;
        histRes.columns = QStringList{
            QStringLiteral("SESS_ID"), QStringLiteral("SQL_TEXT"),
            QStringLiteral("EXEC_TIME"), QStringLiteral("LOGIC_READ_CNT"), QStringLiteral("START_TIME")
        };
        histRes.rows.append(QVector<QVariant>{
            QStringLiteral("88"), QStringLiteral("SELECT * FROM BIG_T"), 950, 12000,
            QStringLiteral("2026-12-24 09:00:00")
        });
        const auto slow = parseDamengSqlHistory(histRes);
        QCOMPARE(int(slow.size()), 1);
        QCOMPARE(slow.at(0).execTimeMs, qint64(950));
        QCOMPARE(slow.at(0).logicalReads, qint64(12000));
    }

    void dialogCreationPageSwitchingPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("DM8 Test");
        profile.driver = DatabaseKind::Dameng;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 5236;
        profile.user = QStringLiteral("SYSDBA");
        profile.database = QStringLiteral("DAMENG");

        QPointer<ui::DamengToolsDialog> dialog = new ui::DamengToolsDialog(profile);
        QVERIFY(dialog->testAttribute(Qt::WA_DeleteOnClose));
        dialog->show();

        auto *sidebar = dialog->findChild<QListWidget *>(QStringLiteral("damengToolsSidebar"));
        auto *pages = dialog->findChild<QStackedWidget *>(QStringLiteral("damengToolsPages"));
        auto *console = dialog->findChild<QPlainTextEdit *>(QStringLiteral("damengToolsConsole"));
        auto *previewBackupBtn = dialog->findChild<QPushButton *>(QStringLiteral("damengPreviewBackupButton"));
        auto *genDexpBtn = dialog->findChild<QPushButton *>(QStringLiteral("damengGenDexpButton"));
        auto *genDimpBtn = dialog->findChild<QPushButton *>(QStringLiteral("damengGenDimpButton"));

        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(previewBackupBtn != nullptr);
        QVERIFY(genDexpBtn != nullptr);
        QVERIFY(genDimpBtn != nullptr);
        QCOMPARE(sidebar->count(), 4);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
        }

        // Switch to Backup page and trigger SQL/CLI previews
        sidebar->setCurrentRow(2);
        QCoreApplication::processEvents();
        previewBackupBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("BACKUP DATABASE FULL")));

        genDexpBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("dexp USERID=SYSDBA/\"<PASSWORD>\"")));

        genDimpBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("dimp USERID=SYSDBA/\"<PASSWORD>\"")));

        // Verify all 4 built-in themes refresh cleanly without error
        const QStringList themes{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        const QString previousTheme = currentThemeId();
        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            ui::notifyThemeRefreshes();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(previousTheme);
        ui::notifyThemeRefreshes();

        dialog->close();
        QCoreApplication::processEvents();
        QVERIFY(dialog.isNull());
    }
};

QTEST_MAIN(DamengDbaTest)
#include "dameng_dba_test.moc"
