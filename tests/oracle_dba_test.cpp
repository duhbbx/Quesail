// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "oracle_tools_dialog.hpp"
#include "quesail/oracle_dba.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class OracleDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void cdbAndPdbSqlBuilders() {
        QCOMPARE(buildOracleCdbCheckSql(), QStringLiteral("SELECT CDB, NAME, OPEN_MODE FROM V$DATABASE"));
        QCOMPARE(buildOraclePdbsSql(),
                 QStringLiteral("SELECT CON_ID, NAME, OPEN_MODE, RESTRICTED, ROUND(TOTAL_SIZE/1048576), RECOVERY_STATUS FROM V$PDBS ORDER BY CON_ID"));
        QCOMPARE(buildOracleSetContainerSql(QStringLiteral("ORCLPDB1")),
                 QStringLiteral("ALTER SESSION SET CONTAINER = ORCLPDB1"));
        QCOMPARE(buildOraclePdbActionSql(QStringLiteral("ORCLPDB1"), OraclePdbAction::OpenReadWrite),
                 QStringLiteral("ALTER PLUGGABLE DATABASE ORCLPDB1 OPEN READ WRITE"));
        QCOMPARE(buildOraclePdbActionSql(QStringLiteral("ORCLPDB1"), OraclePdbAction::OpenReadOnly),
                 QStringLiteral("ALTER PLUGGABLE DATABASE ORCLPDB1 OPEN READ ONLY"));
        QCOMPARE(buildOraclePdbActionSql(QStringLiteral("ORCLPDB1"), OraclePdbAction::CloseImmediate),
                 QStringLiteral("ALTER PLUGGABLE DATABASE ORCLPDB1 CLOSE IMMEDIATE"));
        QCOMPARE(buildOraclePdbActionSql(QStringLiteral("ORCLPDB1"), OraclePdbAction::SaveState),
                 QStringLiteral("ALTER PLUGGABLE DATABASE ORCLPDB1 SAVE STATE"));
        QCOMPARE(buildOraclePdbActionSql(QStringLiteral("ORCLPDB1"), OraclePdbAction::DiscardState),
                 QStringLiteral("ALTER PLUGGABLE DATABASE ORCLPDB1 DISCARD STATE"));

        QVERIFY_EXCEPTION_THROWN(buildOracleSetContainerSql(QString()), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildOraclePdbActionSql(QStringLiteral("PDB1; DROP USER x"), OraclePdbAction::OpenReadWrite),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildOraclePdbActionSql(QStringLiteral("PDB1--bad"), OraclePdbAction::SaveState),
                                 std::runtime_error);
    }

    void catalogObjectSqlBuildersAndNoRawPasswords() {
        QVERIFY(buildOracleDbLinksSql().contains(QStringLiteral("FROM ALL_DB_LINKS")));
        QVERIFY(buildOracleDbLinksSql(QStringLiteral("hr")).contains(QStringLiteral("WHERE OWNER = 'HR'")));

        const QString createLink = buildOracleCreateDbLinkSql(
            QStringLiteral("SALES.WORLD"), QStringLiteral("remote_user"), QStringLiteral("prod:1521/SALES"), true);
        QVERIFY(createLink.contains(QStringLiteral("CREATE PUBLIC DATABASE LINK")));
        QVERIFY(createLink.contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(!createLink.contains(QStringLiteral("secret")));
        QCOMPARE(buildOracleDropDbLinkSql(QStringLiteral("SALES.WORLD"), true),
                 QStringLiteral("DROP PUBLIC DATABASE LINK \"SALES\".\"WORLD\""));
        QCOMPARE(buildOracleDropDbLinkSql(QStringLiteral("APP_LINK"), false),
                 QStringLiteral("DROP DATABASE LINK \"APP_LINK\""));

        QVERIFY(buildOracleDirectoriesSql().contains(QStringLiteral("FROM ALL_DIRECTORIES")));
        QVERIFY(buildOracleDirectoriesSql(QStringLiteral("sys")).contains(QStringLiteral("WHERE OWNER = 'SYS'")));
        QCOMPARE(buildOracleCreateDirectorySql(QStringLiteral("DATA_PUMP_DIR"), QStringLiteral("/u01/dp'dump")),
                 QStringLiteral("CREATE OR REPLACE DIRECTORY DATA_PUMP_DIR AS '/u01/dp''dump'"));
        QCOMPARE(buildOracleDropDirectorySql(QStringLiteral("DATA_PUMP_DIR")),
                 QStringLiteral("DROP DIRECTORY DATA_PUMP_DIR"));

        QVERIFY(buildOracleMviewLogsSql().contains(QStringLiteral("FROM ALL_MVIEW_LOGS")));
        QVERIFY(buildOracleMviewLogsSql(QStringLiteral("scott")).contains(QStringLiteral("WHERE LOG_OWNER = 'SCOTT'")));

        QVERIFY_EXCEPTION_THROWN(buildOracleCreateDbLinkSql(QString(), QStringLiteral("u"), QStringLiteral("h")),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildOracleCreateDirectorySql(QStringLiteral("DIR;BAD"), QStringLiteral("/tmp")),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildOracleCreateDirectorySql(QStringLiteral("GOOD_DIR"), QString()),
                                 std::runtime_error);
    }

    void recycleBinSqlBuilders() {
        QVERIFY(buildOracleRecycleBinSql().contains(QStringLiteral("FROM USER_RECYCLEBIN")));
        QCOMPARE(buildOracleFlashbackDropSql(QStringLiteral("BIN$abc123==$0")),
                 QStringLiteral("FLASHBACK TABLE \"BIN$abc123==$0\" TO BEFORE DROP"));
        QCOMPARE(buildOracleFlashbackDropSql(QStringLiteral("BIN$abc123==$0"), QStringLiteral("ORDERS_RESTORED")),
                 QStringLiteral("FLASHBACK TABLE \"BIN$abc123==$0\" TO BEFORE DROP RENAME TO \"ORDERS_RESTORED\""));
        QCOMPARE(buildOraclePurgeObjectSql(QStringLiteral("BIN$abc123==$0"), QStringLiteral("TABLE")),
                 QStringLiteral("PURGE TABLE \"BIN$abc123==$0\""));
        QCOMPARE(buildOraclePurgeObjectSql(QStringLiteral("BIN$idx1==$0"), QStringLiteral("index")),
                 QStringLiteral("PURGE INDEX \"BIN$idx1==$0\""));
        QCOMPARE(buildOraclePurgeRecycleBinSql(false), QStringLiteral("PURGE RECYCLEBIN"));
        QCOMPARE(buildOraclePurgeRecycleBinSql(true), QStringLiteral("PURGE DBA_RECYCLEBIN"));

        QVERIFY_EXCEPTION_THROWN(buildOracleFlashbackDropSql(QStringLiteral("BIN$bad;DROP")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildOraclePurgeObjectSql(QStringLiteral("BIN$abc==$0"), QStringLiteral("SCHEMA")),
                                 std::runtime_error);
    }

    void topSqlAndDataPumpBuilders() {
        const QString byElapsed = buildOracleTopSqlQuery(25, QStringLiteral("elapsed"));
        QVERIFY(byElapsed.contains(QStringLiteral("ORDER BY ELAPSED_TIME DESC")));
        QVERIFY(byElapsed.contains(QStringLiteral("ROWNUM <= 25")));

        QVERIFY(buildOracleTopSqlQuery(999, QStringLiteral("cpu")).contains(QStringLiteral("ORDER BY CPU_TIME DESC")));
        QVERIFY(buildOracleTopSqlQuery(999, QStringLiteral("cpu")).contains(QStringLiteral("ROWNUM <= 200")));
        QVERIFY(buildOracleTopSqlQuery(0, QStringLiteral("buffer_gets")).contains(QStringLiteral("ORDER BY BUFFER_GETS DESC")));
        QVERIFY(buildOracleTopSqlQuery(10, QStringLiteral("disk_reads")).contains(QStringLiteral("ORDER BY DISK_READS DESC")));

        QCOMPARE(buildOracleDisplayCursorSql(QStringLiteral("abc123DEF4567"), 2, QStringLiteral("ALLSTATS LAST")),
                 QStringLiteral("SELECT * FROM TABLE(DBMS_XPLAN.DISPLAY_CURSOR('abc123DEF4567', 2, 'ALLSTATS LAST'))"));
        QVERIFY_EXCEPTION_THROWN(buildOracleDisplayCursorSql(QStringLiteral("bad'sql")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildOracleDisplayCursorSql(QStringLiteral("abc123"), 0, QStringLiteral("BAD'FMT")),
                                 std::runtime_error);

        OracleDataPumpOptions expOpt;
        expOpt.isImport = false;
        expOpt.directory = QStringLiteral("DATA_PUMP_DIR");
        expOpt.dumpFile = QStringLiteral("hr_%U.dmp");
        expOpt.logFile = QStringLiteral("hr_exp.log");
        expOpt.schemas = QStringLiteral("HR");
        expOpt.parallel = 4;
        expOpt.compressionAll = true;
        expOpt.username = QStringLiteral("system/SuperSecretPwd");
        expOpt.connectIdentifier = QStringLiteral("ORCLPDB1");

        const QString par = buildOracleDataPumpParFile(expOpt);
        QVERIFY(par.contains(QStringLiteral("DIRECTORY=DATA_PUMP_DIR")));
        QVERIFY(par.contains(QStringLiteral("DUMPFILE=hr_%U.dmp")));
        QVERIFY(par.contains(QStringLiteral("COMPRESSION=ALL")));
        QVERIFY(par.contains(QStringLiteral("PARALLEL=4")));
        QVERIFY(!par.contains(QStringLiteral("SuperSecretPwd")));

        const QString expCmd = buildOracleDataPumpCommand(expOpt, QStringLiteral("/tmp/hr job.par"));
        QVERIFY(expCmd.startsWith(QStringLiteral("expdp ")));
        QVERIFY(expCmd.contains(QStringLiteral("userid=system@ORCLPDB1")));
        QVERIFY(expCmd.contains(QStringLiteral("parfile='/tmp/hr job.par'")));
        QVERIFY(!expCmd.contains(QStringLiteral("SuperSecretPwd")));

        OracleDataPumpOptions impOpt = expOpt;
        impOpt.isImport = true;
        impOpt.remapSchema = QStringLiteral("HR:HR_DEV");
        impOpt.tableExistsAction = QStringLiteral("replace");
        const QString impPar = buildOracleDataPumpParFile(impOpt);
        QVERIFY(impPar.contains(QStringLiteral("REMAP_SCHEMA=HR:HR_DEV")));
        QVERIFY(impPar.contains(QStringLiteral("TABLE_EXISTS_ACTION=REPLACE")));
        QVERIFY(!impPar.contains(QStringLiteral("COMPRESSION=ALL")));
        const QString impCmd = buildOracleDataPumpCommand(impOpt, QStringLiteral("/tmp/imp.par"));
        QVERIFY(impCmd.startsWith(QStringLiteral("impdp ")));

        OracleDataPumpOptions badOpt = expOpt;
        badOpt.dumpFile = QStringLiteral("a.dmp\nPASSWORD=oops");
        QVERIFY_EXCEPTION_THROWN(buildOracleDataPumpParFile(badOpt), std::runtime_error);
        OracleDataPumpOptions badAction = impOpt;
        badAction.tableExistsAction = QStringLiteral("DROP_ALL");
        QVERIFY_EXCEPTION_THROWN(buildOracleDataPumpParFile(badAction), std::runtime_error);
    }

    void parsersHandleExpectedRows() {
        QueryResult cdbRes;
        cdbRes.rows.append(QVector<QVariant>{QStringLiteral("YES"), QStringLiteral("ORCLCDB"), QStringLiteral("READ WRITE")});
        const OracleCdbInfo cdb = parseOracleCdbCheck(cdbRes);
        QVERIFY(cdb.isCdb);
        QCOMPARE(cdb.name, QStringLiteral("ORCLCDB"));
        QCOMPARE(cdb.openMode, QStringLiteral("READ WRITE"));

        QueryResult pdbRes;
        pdbRes.rows.append(QVector<QVariant>{3, QStringLiteral("ORCLPDB1"), QStringLiteral("READ WRITE"),
                                             QStringLiteral("NO"), 2048, QStringLiteral("ENABLED")});
        const auto pdbs = parseOraclePdbs(pdbRes);
        QCOMPARE(int(pdbs.size()), 1);
        QCOMPARE(pdbs.at(0).conId, 3);
        QCOMPARE(pdbs.at(0).name, QStringLiteral("ORCLPDB1"));
        QCOMPARE(pdbs.at(0).totalSizeMb, qint64(2048));

        QueryResult linkRes;
        linkRes.rows.append(QVector<QVariant>{QStringLiteral("PUBLIC"), QStringLiteral("SALES.WORLD"),
                                              QStringLiteral("APP"), QStringLiteral("prod/SALES"), QStringLiteral("2026-01-01")});
        const auto links = parseOracleDbLinks(linkRes);
        QCOMPARE(int(links.size()), 1);
        QCOMPARE(links.at(0).owner, QStringLiteral("PUBLIC"));
        QCOMPARE(links.at(0).name, QStringLiteral("SALES.WORLD"));

        QueryResult dirRes;
        dirRes.rows.append(QVector<QVariant>{QStringLiteral("SYS"), QStringLiteral("DATA_PUMP_DIR"), QStringLiteral("/u01/dp")});
        const auto dirs = parseOracleDirectories(dirRes);
        QCOMPARE(int(dirs.size()), 1);
        QCOMPARE(dirs.at(0).path, QStringLiteral("/u01/dp"));

        QueryResult mviewRes;
        mviewRes.rows.append(QVector<QVariant>{QStringLiteral("HR"), QStringLiteral("EMPLOYEES"),
                                               QStringLiteral("MLOG$_EMPLOYEES"), QStringLiteral("NO"),
                                               QStringLiteral("YES"), QStringLiteral("NO")});
        const auto logs = parseOracleMviewLogs(mviewRes);
        QCOMPARE(int(logs.size()), 1);
        QCOMPARE(logs.at(0).logTable, QStringLiteral("MLOG$_EMPLOYEES"));

        QueryResult binRes;
        binRes.rows.append(QVector<QVariant>{QStringLiteral("BIN$xyz==$0"), QStringLiteral("OLD_TBL"),
                                             QStringLiteral("TABLE"), QStringLiteral("DROP"),
                                             QStringLiteral("2026-02-01:12:00:00"), QStringLiteral("YES"), 16});
        const auto bins = parseOracleRecycleBin(binRes);
        QCOMPARE(int(bins.size()), 1);
        QCOMPARE(bins.at(0).originalName, QStringLiteral("OLD_TBL"));
        QCOMPARE(bins.at(0).spaceBlocks, qint64(16));

        QueryResult sqlRes;
        sqlRes.rows.append(QVector<QVariant>{QStringLiteral("0abc123def456"), 0, 120, 456.75, 123.5,
                                             8900, 320, QStringLiteral("HR"), QStringLiteral("SELECT * FROM employees")});
        const auto sqls = parseOracleTopSql(sqlRes);
        QCOMPARE(int(sqls.size()), 1);
        QCOMPARE(sqls.at(0).sqlId, QStringLiteral("0abc123def456"));
        QCOMPARE(sqls.at(0).elapsedMs, 456.75);
        QCOMPARE(sqls.at(0).bufferGets, qint64(8900));
    }

    void dialogPagesDataPumpAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test Oracle");
        profile.driver = DatabaseKind::Oracle;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 1521;
        profile.database = QStringLiteral("ORCLPDB1");
        profile.user = QStringLiteral("system");

        auto *dlg = new ui::OracleToolsDialog(profile);
        dlg->show();
        QCoreApplication::processEvents();

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("oracleSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("oraclePages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("oracleConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(sidebar->count(), 5);
        QCOMPARE(pages->count(), 5);

        for (int i = 0; i < 5; ++i) {
            sidebar->setCurrentRow(i);
            QCoreApplication::processEvents();
            QCOMPARE(pages->currentIndex(), i);
        }

        auto *genParBtn = dlg->findChild<QPushButton *>(QStringLiteral("oracleDpGenerateParBtn"));
        QVERIFY(genParBtn != nullptr);
        genParBtn->click();
        QCoreApplication::processEvents();
        QVERIFY(console->toPlainText().contains(QStringLiteral("DIRECTORY=DATA_PUMP_DIR")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("DUMPFILE=export_%U.dmp")));

        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        for (int i = 0; i < int(themes.size()); ++i) {
            ui::setCurrentThemeId(themes.at(i));
            ui::applyTheme(dlg);
            ui::notifyThemeRefreshes();
            QCoreApplication::processEvents();
        }
        ui::setCurrentThemeId(QStringLiteral("light"));

        dlg->close();
        QCoreApplication::processEvents();
    }
};

QTEST_MAIN(OracleDbaTest)
#include "oracle_dba_test.moc"
