// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dameng_tools_ops_page.hpp"
#include "oracle_tools_ops_page.hpp"
#include "quesail/dameng_dba_ops.hpp"
#include "quesail/oracle_dba_ops.hpp"
#include "quesail/sqlserver_dba_ops.hpp"
#include "quesail/ui_theme.hpp"
#include "sqlserver_tools_ops_page.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class DbaWave2OpsTest final : public QObject {
    Q_OBJECT

private slots:
    void sqlServerOpsBuildersAndValidation() {
        const QString jobsSql = buildSqlServerAgentJobsSql(50);
        QVERIFY(jobsSql.contains(QStringLiteral("TOP (50)")));
        QVERIFY(jobsSql.contains(QStringLiteral("msdb.dbo.sysjobs")));
        QVERIFY(jobsSql.contains(QStringLiteral("msdb.dbo.sysjobhistory")));

        const QString startSql = buildSqlServerStartAgentJobSql(
            QStringLiteral("Nightly's ETL"), QStringLiteral("Step 1"));
        QVERIFY(startSql.contains(QStringLiteral("EXEC msdb.dbo.sp_start_job @job_name = N'Nightly''s ETL'")));
        QVERIFY(startSql.contains(QStringLiteral("@step_name = N'Step 1'")));

        const QString stopSql = buildSqlServerStopAgentJobSql(QStringLiteral("Nightly ETL"));
        QVERIFY(stopSql.contains(QStringLiteral("EXEC msdb.dbo.sp_stop_job @job_name = N'Nightly ETL'")));

        const QString agSql = buildSqlServerAlwaysOnAgSql();
        QVERIFY(agSql.contains(QStringLiteral("sys.dm_hadr_availability_replica_states")));
        QVERIFY(agSql.contains(QStringLiteral("sys.availability_replicas")));
        QVERIFY(agSql.contains(QStringLiteral("sys.availability_groups")));

        const QString blkSql = buildSqlServerBlockingChainSql(120);
        QVERIFY(blkSql.contains(QStringLiteral("sys.dm_exec_requests")));
        QVERIFY(blkSql.contains(QStringLiteral("sys.dm_exec_sessions")));
        QVERIFY(blkSql.contains(QStringLiteral("sys.dm_exec_sql_text")));

        QCOMPARE(buildSqlServerKillSessionSql(55), QStringLiteral("KILL 55;"));

        QVERIFY_EXCEPTION_THROWN(buildSqlServerStartAgentJobSql(QStringLiteral("   ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerStopAgentJobSql(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerKillSessionSql(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerKillSessionSql(-5), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildSqlServerKillSessionSql(40000), std::runtime_error);
    }

    void sqlServerOpsParsers() {
        QueryResult jobRes;
        jobRes.columns = QStringList{
            QStringLiteral("job_id"), QStringLiteral("job_name"), QStringLiteral("enabled"),
            QStringLiteral("category_name"), QStringLiteral("description"),
            QStringLiteral("last_run_status"), QStringLiteral("last_run_time"),
            QStringLiteral("last_run_duration_sec")};
        jobRes.rows.append(QVector<QVariant>{
            QStringLiteral("J-1"), QStringLiteral("BackupJob"), 1, QStringLiteral("Maintenance"),
            QStringLiteral("Full backup"), 1, QStringLiteral("2026-01-01 02:00:00"), 125});
        const auto jobs = parseSqlServerAgentJobs(jobRes);
        QCOMPARE(int(jobs.size()), 1);
        QCOMPARE(jobs.at(0).name, QStringLiteral("BackupJob"));
        QVERIFY(jobs.at(0).enabled);
        QCOMPARE(jobs.at(0).lastRunStatus, QStringLiteral("SUCCEEDED"));
        QCOMPARE(jobs.at(0).lastRunDurationSec, 125);

        QueryResult agRes;
        agRes.columns = QStringList{
            QStringLiteral("group_name"), QStringLiteral("replica_server_name"), QStringLiteral("is_local"),
            QStringLiteral("role_desc"), QStringLiteral("operational_state_desc"),
            QStringLiteral("connected_state_desc"), QStringLiteral("synchronization_health_desc"),
            QStringLiteral("last_commit_time"), QStringLiteral("availability_mode_desc"),
            QStringLiteral("failover_mode_desc")};
        agRes.rows.append(QVector<QVariant>{
            QStringLiteral("AG_PROD"), QStringLiteral("SQLNODE1"), true, QStringLiteral("PRIMARY"),
            QStringLiteral("ONLINE"), QStringLiteral("CONNECTED"), QStringLiteral("HEALTHY"),
            QStringLiteral("2026-01-01 02:01:00"), QStringLiteral("SYNCHRONOUS_COMMIT"),
            QStringLiteral("AUTOMATIC")});
        const auto replicas = parseSqlServerAlwaysOnAg(agRes);
        QCOMPARE(int(replicas.size()), 1);
        QCOMPARE(replicas.at(0).groupName, QStringLiteral("AG_PROD"));
        QCOMPARE(replicas.at(0).role, QStringLiteral("PRIMARY"));
        QVERIFY(replicas.at(0).isLocal);

        QueryResult blkRes;
        blkRes.columns = QStringList{
            QStringLiteral("session_id"), QStringLiteral("blocking_session_id"),
            QStringLiteral("login_name"), QStringLiteral("host_name"),
            QStringLiteral("database_name"), QStringLiteral("wait_type"),
            QStringLiteral("wait_time_ms"), QStringLiteral("status"),
            QStringLiteral("command"), QStringLiteral("sql_text")};
        blkRes.rows.append(QVector<QVariant>{
            52, 0, QStringLiteral("sa"), QStringLiteral("APP-1"), QStringLiteral("Sales"),
            QStringLiteral(""), 0, QStringLiteral("sleeping"), QStringLiteral("AWAITING COMMAND"),
            QStringLiteral("BEGIN TRAN; UPDATE Orders SET X=1;")});
        blkRes.rows.append(QVector<QVariant>{
            61, 52, QStringLiteral("app"), QStringLiteral("APP-2"), QStringLiteral("Sales"),
            QStringLiteral("LCK_M_X"), 8400, QStringLiteral("suspended"), QStringLiteral("UPDATE"),
            QStringLiteral("UPDATE Orders SET X=2;")});
        const auto blks = parseSqlServerBlockingChain(blkRes);
        QCOMPARE(int(blks.size()), 2);
        QVERIFY(blks.at(0).isHeadBlocker);
        QVERIFY(!blks.at(1).isHeadBlocker);
        QCOMPARE(blks.at(1).waitTimeMs, qint64(8400));
    }

    void damengOpsBuildersParsersAndValidation() {
        const QString jobsSql = buildDamengJobsSql(30);
        QVERIFY(jobsSql.contains(QStringLiteral("SYSJOB.SYSJOBS")));
        QVERIFY(jobsSql.contains(QStringLiteral("SYSJOB.SYSJOBHISTORIES")));
        QCOMPARE(buildDamengRunJobSql(42), QStringLiteral("CALL DBMS_JOB.RUN(42);"));
        QCOMPARE(buildDamengStartJobSql(QStringLiteral("NIGHTLY")), QStringLiteral("CALL SP_START_JOB('NIGHTLY');"));

        const QString tsSql = buildDamengTablespacesSql();
        QVERIFY(tsSql.contains(QStringLiteral("DBA_TABLESPACES")));
        QVERIFY(tsSql.contains(QStringLiteral("DBA_DATA_FILES")));

        const QString addDfSql = buildDamengAddDatafileSql(
            QStringLiteral("MAIN"), QStringLiteral("/dmdata/MAIN02.DBF"), 1024, true, 128, 4096);
        QVERIFY(addDfSql.contains(QStringLiteral("ALTER TABLESPACE \"MAIN\" ADD DATAFILE '/dmdata/MAIN02.DBF' SIZE 1024")));
        QVERIFY(addDfSql.contains(QStringLiteral("AUTOEXTEND ON NEXT 128 MAXSIZE 4096")));

        const QString resizeSql = buildDamengResizeDatafileSql(QStringLiteral("/dmdata/MAIN02.DBF"), 2048);
        QCOMPARE(resizeSql, QStringLiteral("ALTER DATABASE DATAFILE '/dmdata/MAIN02.DBF' RESIZE 2048;"));

        QVERIFY(buildDamengArchiveStatusSql().contains(QStringLiteral("V$ARCH_STATUS")));
        QVERIFY(buildDamengArchivedLogsSql(20).contains(QStringLiteral("V$ARCHIVED_LOG")));
        QCOMPARE(buildDamengSwitchLogfileSql(), QStringLiteral("ALTER SYSTEM SWITCH LOGFILE;"));
        const QString delSql = buildDamengDeleteArchiveBeforeSql(QStringLiteral("2026-01-01 12:30:00"));
        QVERIFY(delSql.contains(QStringLiteral("SF_ARCHIVELOG_DELETE_BEFORE_TIME")));

        QVERIFY_EXCEPTION_THROWN(buildDamengRunJobSql(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDamengAddDatafileSql(QStringLiteral("BAD;TS"), QStringLiteral("/a.dbf"), 100), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDamengAddDatafileSql(QStringLiteral("MAIN"), QStringLiteral("/a.dbf"), 100, true, 10, 50), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDamengResizeDatafileSql(QStringLiteral("/a.dbf"), 0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDamengDeleteArchiveBeforeSql(QStringLiteral("not-a-date")), std::runtime_error);

        QueryResult jobRes;
        jobRes.columns = QStringList{
            QStringLiteral("JOB_ID"), QStringLiteral("JOB_NAME"), QStringLiteral("ENABLED"),
            QStringLiteral("CREATOR"), QStringLiteral("LAST_RUN_TIME"),
            QStringLiteral("LAST_ERRCODE"), QStringLiteral("LAST_ERROR_MESSAGE"),
            QStringLiteral("DESCRIPTION")};
        jobRes.rows.append(QVector<QVariant>{7, QStringLiteral("STATS_JOB"), QStringLiteral("1"),
                                             QStringLiteral("SYSDBA"), QStringLiteral("2026-01-01 01:00:00"),
                                             0, QStringLiteral(""), QStringLiteral("Update stats")});
        const auto jobs = parseDamengJobs(jobRes);
        QCOMPARE(int(jobs.size()), 1);
        QCOMPARE(jobs.at(0).jobId, qint64(7));
        QCOMPARE(jobs.at(0).lastRunStatus, QStringLiteral("SUCCEEDED"));

        QueryResult tsRes;
        tsRes.columns = QStringList{
            QStringLiteral("TABLESPACE_NAME"), QStringLiteral("FILE_NAME"), QStringLiteral("TOTAL_MB"),
            QStringLiteral("USED_MB"), QStringLiteral("FREE_MB"), QStringLiteral("USED_PCT"),
            QStringLiteral("AUTOEXTENSIBLE"), QStringLiteral("STATUS")};
        tsRes.rows.append(QVector<QVariant>{
            QStringLiteral("MAIN"), QStringLiteral("/dmdata/MAIN.DBF"), 1024.0, 256.0, 768.0, 25.0,
            QStringLiteral("YES"), QStringLiteral("ONLINE")});
        const auto tsRows = parseDamengTablespaces(tsRes);
        QCOMPARE(int(tsRows.size()), 1);
        QVERIFY(tsRows.at(0).autoExtensible);

        QueryResult archRes;
        archRes.columns = QStringList{
            QStringLiteral("SEQ_NO"), QStringLiteral("ARCH_FILE"), QStringLiteral("ARCH_DIR"),
            QStringLiteral("FIRST_TIME"), QStringLiteral("NEXT_TIME"),
            QStringLiteral("SIZE_MB"), QStringLiteral("STATUS")};
        archRes.rows.append(QVector<QVariant>{
            101, QStringLiteral("/arch/ARCHIVE_101.log"), QStringLiteral("1"),
            QStringLiteral("2026-01-01 00:00:00"), QStringLiteral("2026-01-01 00:10:00"),
            64.5, QStringLiteral("A")});
        const auto archRows = parseDamengArchivedLogs(archRes);
        QCOMPARE(int(archRows.size()), 1);
        QCOMPARE(archRows.at(0).sequence, qint64(101));
    }

    void oracleOpsBuildersParsersAndRmanWizard() {
        const QString tsSql = buildOracleTablespacesSql();
        QVERIFY(tsSql.contains(QStringLiteral("DBA_TABLESPACES")));
        QVERIFY(tsSql.contains(QStringLiteral("DBA_DATA_FILES")));
        QVERIFY(tsSql.contains(QStringLiteral("DBA_FREE_SPACE")));

        const QString addDfSql = buildOracleAddDatafileSql(
            QStringLiteral("USERS"), QStringLiteral("/u01/users02.dbf"), 512, true, 64, 0);
        QVERIFY(addDfSql.contains(QStringLiteral("ALTER TABLESPACE \"USERS\" ADD DATAFILE '/u01/users02.dbf' SIZE 512M")));
        QVERIFY(addDfSql.contains(QStringLiteral("MAXSIZE UNLIMITED")));
        QCOMPARE(buildOracleResizeDatafileSql(QStringLiteral("/u01/users02.dbf"), 1024),
                 QStringLiteral("ALTER DATABASE DATAFILE '/u01/users02.dbf' RESIZE 1024M"));

        const QString schedSql = buildOracleSchedulerJobsSql(QStringLiteral("HR"), 50);
        QVERIFY(schedSql.contains(QStringLiteral("DBA_SCHEDULER_JOBS")));
        QVERIFY(schedSql.contains(QStringLiteral("WHERE OWNER = 'HR'")));
        QCOMPARE(buildOracleSchedulerJobActionSql(QStringLiteral("HR"), QStringLiteral("JOB1"),
                                                  OracleSchedulerJobAction::Run),
                 QStringLiteral("BEGIN DBMS_SCHEDULER.RUN_JOB(name => 'HR.JOB1'); END;"));
        QCOMPARE(buildOracleSchedulerJobActionSql(QStringLiteral("HR"), QStringLiteral("JOB1"),
                                                  OracleSchedulerJobAction::Enable),
                 QStringLiteral("BEGIN DBMS_SCHEDULER.ENABLE(name => 'HR.JOB1'); END;"));
        QCOMPARE(buildOracleSchedulerJobActionSql(QStringLiteral("HR"), QStringLiteral("JOB1"),
                                                  OracleSchedulerJobAction::Disable),
                 QStringLiteral("BEGIN DBMS_SCHEDULER.DISABLE(name => 'HR.JOB1'); END;"));

        QVERIFY(buildOracleSystemWaitEventsSql(25).contains(QStringLiteral("V$SYSTEM_EVENT")));
        QVERIFY(buildOracleAshWaitSummarySql(10, 25).contains(QStringLiteral("V$ACTIVE_SESSION_HISTORY")));

        OracleRmanBackupOptions rmanOpt;
        rmanOpt.level = OracleRmanBackupLevel::IncrementalLevel0;
        rmanOpt.compressedBackupset = true;
        rmanOpt.includeArchiveLog = true;
        rmanOpt.deleteInputArchiveLog = true;
        rmanOpt.includeControlFile = true;
        rmanOpt.channels = 2;
        rmanOpt.retentionRecoveryWindowDays = 14;
        rmanOpt.formatPattern = QStringLiteral("/backup/%d_%T_%U.bkp");
        rmanOpt.tag = QStringLiteral("WEEKLY_L0");
        const QString rmanScript = buildOracleRmanBackupScript(rmanOpt);
        QVERIFY(rmanScript.contains(QStringLiteral("CONFIGURE RETENTION POLICY TO RECOVERY WINDOW OF 14 DAYS;")));
        QVERIFY(rmanScript.contains(QStringLiteral("CONFIGURE CONTROLFILE AUTOBACKUP ON;")));
        QVERIFY(rmanScript.contains(QStringLiteral("ALLOCATE CHANNEL ch2 DEVICE TYPE DISK;")));
        QVERIFY(rmanScript.contains(QStringLiteral("BACKUP AS COMPRESSED BACKUPSET INCREMENTAL LEVEL 0 DATABASE")));
        QVERIFY(rmanScript.contains(QStringLiteral("PLUS ARCHIVELOG DELETE INPUT;")));
        QVERIFY(!rmanScript.contains(QStringLiteral("password="), Qt::CaseInsensitive));

        rmanOpt.tag = QStringLiteral("IDENTIFIED BY secret");
        QVERIFY_EXCEPTION_THROWN(buildOracleRmanBackupScript(rmanOpt), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildOracleSchedulerJobActionSql(QStringLiteral("HR"), QStringLiteral("BAD;JOB"),
                                                                  OracleSchedulerJobAction::Run),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildOracleAddDatafileSql(QStringLiteral("USERS"), QStringLiteral("/a.dbf"), -1),
                                 std::runtime_error);

        QueryResult waitRes;
        waitRes.columns = QStringList{
            QStringLiteral("EVENT_NAME"), QStringLiteral("WAIT_CLASS"), QStringLiteral("TOTAL_WAITS"),
            QStringLiteral("TIME_WAITED_MS"), QStringLiteral("AVG_WAIT_MS")};
        waitRes.rows.append(QVector<QVariant>{
            QStringLiteral("db file sequential read"), QStringLiteral("User I/O"), 1500, 4200.5, 2.8});
        const auto waits = parseOracleWaitEvents(waitRes, QStringLiteral("SYSTEM_EVENT"));
        QCOMPARE(int(waits.size()), 1);
        QCOMPARE(waits.at(0).eventName, QStringLiteral("db file sequential read"));
        QCOMPARE(waits.at(0).source, QStringLiteral("SYSTEM_EVENT"));
    }

    void opsPagesPreviewsAndFourThemes() {
        const QStringList themes = QStringList{
            QStringLiteral("light"), QStringLiteral("dark"),
            QStringLiteral("light-yellow"), QStringLiteral("light-green")};

        ConnectionProfile profile;
        profile.name = QStringLiteral("Wave2Test");
        profile.host = QStringLiteral("127.0.0.1");

        // SQL Server Ops Page
        QStringList sqlLogs;
        profile.driver = DatabaseKind::SQLServer;
        ui::SqlServerOpsPage sqlPage(profile, [&sqlLogs](const QString &msg) { sqlLogs.append(msg); });
        QCOMPARE(sqlPage.objectName(), QStringLiteral("sqlServerOpsPage"));
        if (auto *jobInput = sqlPage.findChild<QLineEdit *>(QStringLiteral("sqlServerAgentJobNameInput")))
            jobInput->setText(QStringLiteral("DailyBackup"));
        auto *startJobBtn = sqlPage.findChild<QPushButton *>(QStringLiteral("sqlServerPreviewStartJobBtn"));
        QVERIFY(startJobBtn != nullptr);
        startJobBtn->click();
        auto *killBtn = sqlPage.findChild<QPushButton *>(QStringLiteral("sqlServerPreviewKillBtn"));
        QVERIFY(killBtn != nullptr);
        killBtn->click();
        QVERIFY(sqlLogs.join(QLatin1Char('\n')).contains(QStringLiteral("sp_start_job")));
        QVERIFY(sqlLogs.join(QLatin1Char('\n')).contains(QStringLiteral("KILL ")));

        // Dameng Ops Page
        QStringList dmLogs;
        profile.driver = DatabaseKind::Dameng;
        ui::DamengOpsPage dmPage(profile, [&dmLogs](const QString &msg) { dmLogs.append(msg); });
        QCOMPARE(dmPage.objectName(), QStringLiteral("damengOpsPage"));
        auto *dmRunBtn = dmPage.findChild<QPushButton *>(QStringLiteral("damengPreviewRunJobBtn"));
        auto *dmAddDfBtn = dmPage.findChild<QPushButton *>(QStringLiteral("damengPreviewAddDfBtn"));
        auto *dmSwitchBtn = dmPage.findChild<QPushButton *>(QStringLiteral("damengPreviewSwitchLogBtn"));
        QVERIFY(dmRunBtn && dmAddDfBtn && dmSwitchBtn);
        dmRunBtn->click();
        dmAddDfBtn->click();
        dmSwitchBtn->click();
        const QString dmJoined = dmLogs.join(QLatin1Char('\n'));
        QVERIFY(dmJoined.contains(QStringLiteral("DBMS_JOB.RUN")));
        QVERIFY(dmJoined.contains(QStringLiteral("ALTER TABLESPACE")));
        QVERIFY(dmJoined.contains(QStringLiteral("SWITCH LOGFILE")));

        // Oracle Ops Page
        QStringList oraLogs;
        profile.driver = DatabaseKind::Oracle;
        ui::OracleOpsPage oraPage(profile, [&oraLogs](const QString &msg) { oraLogs.append(msg); });
        QCOMPARE(oraPage.objectName(), QStringLiteral("oracleOpsPage"));
        auto *oraAddDfBtn = oraPage.findChild<QPushButton *>(QStringLiteral("oraclePreviewAddDfBtn"));
        auto *oraSchedBtn = oraPage.findChild<QPushButton *>(QStringLiteral("oraclePreviewRunJobBtn"));
        auto *oraRmanBtn = oraPage.findChild<QPushButton *>(QStringLiteral("oraclePreviewRmanBtn"));
        QVERIFY(oraAddDfBtn && oraSchedBtn && oraRmanBtn);
        oraAddDfBtn->click();
        oraSchedBtn->click();
        oraRmanBtn->click();
        const QString oraJoined = oraLogs.join(QLatin1Char('\n'));
        QVERIFY(oraJoined.contains(QStringLiteral("ALTER TABLESPACE")));
        QVERIFY(oraJoined.contains(QStringLiteral("DBMS_SCHEDULER.RUN_JOB")));
        QVERIFY(oraJoined.contains(QStringLiteral("CONFIGURE RETENTION POLICY")));

        for (int i = 0; i < int(themes.size()); ++i) {
            ui::setCurrentThemeId(themes.at(i));
            sqlPage.refreshThemeStyles();
            dmPage.refreshThemeStyles();
            oraPage.refreshThemeStyles();
        }
        sqlPage.cancelActiveTask();
        dmPage.cancelActiveTask();
        oraPage.cancelActiveTask();
    }
};

QTEST_MAIN(DbaWave2OpsTest)
#include "dba_wave2_ops_test.moc"
