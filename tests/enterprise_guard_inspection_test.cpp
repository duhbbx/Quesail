#include "quesail/database.hpp"
#include "quesail/health_inspection.hpp"
#include "quesail/recovery_wizard.hpp"
#include "quesail/sql_policy_guard.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

class EnterpriseGuardInspectionTest final : public QObject {
    Q_OBJECT

private slots:
    void sqlPolicyEnvEvaluation() {
        const SqlPolicyRuleSet rules = defaultEnterpriseSqlPolicyRuleSet();
        QVERIFY(rules.rules.size() >= 6);
        QCOMPARE(rules.maxWriteStatementsPerRun, 50);

        const QString highRiskSql = QStringLiteral(
            "DROP TABLE legacy_audit;\n"
            "TRUNCATE TABLE temp_events;\n"
            "DELETE FROM orders;\n"
            "UPDATE customers SET tier = 'vip' WHERE 1 = 1;");

        // Production must block DROP / TRUNCATE / unfiltered DELETE / always-true UPDATE
        const SqlPolicyEvaluation prodEval = evaluateSqlPolicy(
            DatabaseKind::MySQL, ConnectionEnvironment::Production, highRiskSql, rules);
        QVERIFY(!prodEval.allowed);
        QCOMPARE(prodEval.effectiveAction, SqlPolicyAction::Block);
        QCOMPARE(prodEval.violations.size(), 4);

        // Staging requires rollback plan
        const SqlPolicyEvaluation stagingEval = evaluateSqlPolicy(
            DatabaseKind::MySQL, ConnectionEnvironment::Staging, highRiskSql, rules);
        QVERIFY(stagingEval.allowed);
        QVERIFY(stagingEval.requiresRollbackPlan);
        QCOMPARE(stagingEval.effectiveAction, SqlPolicyAction::RequireRollbackPlan);
        QCOMPARE(stagingEval.violations.size(), 4);

        // Development warns without blocking
        const SqlPolicyEvaluation devEval = evaluateSqlPolicy(
            DatabaseKind::MySQL, ConnectionEnvironment::Development, highRiskSql, rules);
        QVERIFY(devEval.allowed);
        QVERIFY(!devEval.requiresRollbackPlan);
        QCOMPARE(devEval.effectiveAction, SqlPolicyAction::Warn);
        QCOMPARE(devEval.violations.size(), 4);

        // Safe filtered DML should pass cleanly even in production
        const SqlPolicyEvaluation safeProd = evaluateSqlPolicy(
            DatabaseKind::PostgreSQL,
            ConnectionEnvironment::Production,
            QStringLiteral("UPDATE orders SET status = 'shipped' WHERE id = 42;"),
            rules);
        QVERIFY(safeProd.allowed);
        QCOMPARE(safeProd.effectiveAction, SqlPolicyAction::Allow);
        QVERIFY(safeProd.violations.isEmpty());

        // Multi-write batch limit enforcement
        SqlPolicyRuleSet strictBatch = rules;
        strictBatch.maxWriteStatementsPerRun = 3;
        const QString batchSql = QStringLiteral(
            "INSERT INTO t(a) VALUES (1);\n"
            "INSERT INTO t(a) VALUES (2);\n"
            "INSERT INTO t(a) VALUES (3);\n"
            "INSERT INTO t(a) VALUES (4);");
        const SqlPolicyEvaluation batchProd = evaluateSqlPolicy(
            DatabaseKind::PostgreSQL, ConnectionEnvironment::Production, batchSql, strictBatch);
        QVERIFY(!batchProd.allowed);
        QCOMPARE(batchProd.effectiveAction, SqlPolicyAction::Block);
        QVERIFY(!batchProd.violations.isEmpty());
        QCOMPARE(batchProd.violations.first().ruleId, QStringLiteral("multi_write_batch"));

        // JSON serialize / parse roundtrip & file I/O
        const QJsonObject jsonObj = serializeSqlPolicyRuleSet(strictBatch);
        QString parseErr;
        const SqlPolicyRuleSet parsed = parseSqlPolicyRuleSet(jsonObj, &parseErr);
        QVERIFY2(parseErr.isEmpty(), qPrintable(parseErr));
        QCOMPARE(parsed.name, strictBatch.name);
        QCOMPARE(parsed.maxWriteStatementsPerRun, 3);
        QCOMPARE(parsed.rules.size(), strictBatch.rules.size());
        for (int i = 0; i < strictBatch.rules.size(); ++i) {
            QCOMPARE(parsed.rules[i].id, strictBatch.rules[i].id);
            QCOMPARE(parsed.rules[i].enabled, strictBatch.rules[i].enabled);
            QCOMPARE(parsed.rules[i].productionAction, strictBatch.rules[i].productionAction);
            QCOMPARE(parsed.rules[i].stagingAction, strictBatch.rules[i].stagingAction);
            QCOMPARE(parsed.rules[i].devAction, strictBatch.rules[i].devAction);
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString policyPath = dir.filePath(QStringLiteral("policy.json"));
        QString fileErr;
        QVERIFY2(saveSqlPolicyRuleSetFile(policyPath, strictBatch, &fileErr), qPrintable(fileErr));
        SqlPolicyRuleSet loaded;
        QVERIFY2(loadSqlPolicyRuleSetFile(policyPath, loaded, &fileErr), qPrintable(fileErr));
        QCOMPARE(loaded.maxWriteStatementsPerRun, 3);
        QCOMPARE(loaded.rules.size(), strictBatch.rules.size());
    }

    void preChangeRollbackPlan() {
        // MySQL DELETE
        const PreChangeRollbackPlan mysqlDel = buildPreChangeRollbackPlan(
            DatabaseKind::MySQL,
            QStringLiteral("shop"),
            QStringLiteral("DELETE FROM orders WHERE status = 'cancelled' AND id < 100;"));
        QVERIFY(mysqlDel.supported);
        QVERIFY(mysqlDel.reversible);
        QCOMPARE(mysqlDel.operation, QStringLiteral("DELETE"));
        QVERIFY(mysqlDel.targetTable.contains(QStringLiteral("`shop`.`orders`")));
        QVERIFY(mysqlDel.snapshotBackupSql.contains(QStringLiteral("CREATE TABLE `shop`.`orders_bak_prechange` AS SELECT * FROM `shop`.`orders` WHERE status = 'cancelled' AND id < 100;")));
        QVERIFY(mysqlDel.affectedPreviewSql.contains(QStringLiteral("SELECT * FROM `shop`.`orders` WHERE status = 'cancelled' AND id < 100;")));
        QVERIFY(mysqlDel.rollbackSql.contains(QStringLiteral("INSERT INTO `shop`.`orders`")));

        // PostgreSQL UPDATE
        const PreChangeRollbackPlan pgUpd = buildPreChangeRollbackPlan(
            DatabaseKind::PostgreSQL,
            QStringLiteral("public"),
            QStringLiteral("UPDATE accounts SET balance = balance - 50, updated_at = now() WHERE id = 7;"));
        QVERIFY(pgUpd.supported);
        QVERIFY(pgUpd.reversible);
        QCOMPARE(pgUpd.operation, QStringLiteral("UPDATE"));
        QVERIFY(pgUpd.snapshotBackupSql.contains(QStringLiteral("CREATE TABLE \"public\".\"accounts_bak_prechange\" AS SELECT * FROM \"public\".\"accounts\" WHERE id = 7;")));
        QVERIFY(pgUpd.rollbackSql.contains(QStringLiteral("\"balance\" = b.\"balance\"")));
        QVERIFY(pgUpd.rollbackSql.contains(QStringLiteral("\"updated_at\" = b.\"updated_at\"")));

        // SQL Server TRUNCATE (uses SELECT ... INTO and marks irreversible)
        const PreChangeRollbackPlan mssqlTrunc = buildPreChangeRollbackPlan(
            DatabaseKind::SQLServer,
            QStringLiteral("dbo"),
            QStringLiteral("TRUNCATE TABLE audit_log;"));
        QVERIFY(mssqlTrunc.supported);
        QVERIFY(!mssqlTrunc.reversible);
        QCOMPARE(mssqlTrunc.operation, QStringLiteral("TRUNCATE"));
        QVERIFY(mssqlTrunc.snapshotBackupSql.contains(QStringLiteral("SELECT * INTO [dbo].[audit_log_bak_prechange] FROM [dbo].[audit_log];")));
        QVERIFY(!mssqlTrunc.warnings.isEmpty());

        // DROP TABLE
        const PreChangeRollbackPlan dropPlan = buildPreChangeRollbackPlan(
            DatabaseKind::PostgreSQL,
            QString(),
            QStringLiteral("DROP TABLE IF EXISTS temp_import;"));
        QVERIFY(dropPlan.supported);
        QVERIFY(!dropPlan.reversible);
        QCOMPARE(dropPlan.operation, QStringLiteral("DROP TABLE"));
        QVERIFY(dropPlan.snapshotBackupSql.contains(QStringLiteral("CREATE TABLE \"temp_import_bak_prechange\" AS SELECT * FROM \"temp_import\";")));
        QVERIFY(!dropPlan.warnings.isEmpty());
    }

    void recoveryWizardScripts() {
        // Oracle Flashback Table
        {
            RecoveryPlanRequest req;
            req.driver = DatabaseKind::Oracle;
            req.mode = RecoveryMode::OracleFlashbackTable;
            req.schema = QStringLiteral("app_owner");
            req.tableName = QStringLiteral("orders");
            req.timestampIso = QStringLiteral("2026-12-01T10:15:30Z");
            const RecoveryPlan plan = buildRecoveryPlan(req);
            QVERIFY2(plan.supported, qPrintable(plan.error));
            QVERIFY(plan.preflightSql.contains(QStringLiteral("row_movement")));
            QVERIFY(plan.previewSql.contains(QStringLiteral("AS OF TIMESTAMP TO_TIMESTAMP('2026-12-01 10:15:30'")));
            QVERIFY(plan.recoveryScript.contains(QStringLiteral("ENABLE ROW MOVEMENT")));
            QVERIFY(plan.recoveryScript.contains(QStringLiteral("FLASHBACK TABLE \"app_owner\".\"orders\" TO TIMESTAMP")));
            QVERIFY(plan.verificationSql.contains(QStringLiteral("COUNT(*)")));
        }

        // Oracle Flashback Query with SCN
        {
            RecoveryPlanRequest req;
            req.driver = DatabaseKind::OceanBaseOracle;
            req.mode = RecoveryMode::OracleFlashbackQuery;
            req.tableName = QStringLiteral("ledger");
            req.scn = QStringLiteral("987654321");
            const RecoveryPlan plan = buildRecoveryPlan(req);
            QVERIFY2(plan.supported, qPrintable(plan.error));
            QVERIFY(plan.previewSql.contains(QStringLiteral("AS OF SCN 987654321")));
            QVERIFY(plan.recoveryScript.contains(QStringLiteral("CREATE TABLE \"ledger_fb_snap\"")));
        }

        // Oracle RecycleBin
        {
            RecoveryPlanRequest req;
            req.driver = DatabaseKind::Dameng;
            req.mode = RecoveryMode::OracleRecycleBin;
            req.tableName = QStringLiteral("dropped_items");
            const RecoveryPlan plan = buildRecoveryPlan(req);
            QVERIFY2(plan.supported, qPrintable(plan.error));
            QVERIFY(plan.preflightSql.contains(QStringLiteral("user_recyclebin")));
            QVERIFY(plan.recoveryScript.contains(QStringLiteral("FLASHBACK TABLE \"dropped_items\" TO BEFORE DROP")));
        }

        // MySQL Binlog PITR
        {
            RecoveryPlanRequest req;
            req.driver = DatabaseKind::MySQL;
            req.mode = RecoveryMode::MysqlBinlogPitr;
            req.schema = QStringLiteral("prod_db");
            req.tableName = QStringLiteral("payments");
            req.timestampIso = QStringLiteral("2026-12-01 09:00:00");
            req.stopTimestampIso = QStringLiteral("2026-12-01 09:05:00");
            req.binlogFiles = QStringLiteral("mysql-bin.000101, mysql-bin.000102");
            const RecoveryPlan plan = buildRecoveryPlan(req);
            QVERIFY2(plan.supported, qPrintable(plan.error));
            QVERIFY(plan.preflightSql.contains(QStringLiteral("SHOW BINARY LOGS")));
            QVERIFY(plan.previewSql.contains(QStringLiteral("mysqlbinlog")));
            QVERIFY(plan.recoveryScript.contains(QStringLiteral("--start-datetime=\"2026-12-01 09:00:00\"")));
            QVERIFY(plan.recoveryScript.contains(QStringLiteral("--stop-datetime=\"2026-12-01 09:05:00\"")));
            QVERIFY(plan.recoveryScript.contains(QStringLiteral("mysql-bin.000101 mysql-bin.000102")));
        }

        // PostgreSQL WAL PITR
        {
            RecoveryPlanRequest req;
            req.driver = DatabaseKind::PostgreSQL;
            req.mode = RecoveryMode::PostgresWalPitr;
            req.tableName = QStringLiteral("users");
            req.timestampIso = QStringLiteral("2026-12-01 08:30:00");
            const RecoveryPlan plan = buildRecoveryPlan(req);
            QVERIFY2(plan.supported, qPrintable(plan.error));
            QVERIFY(plan.preflightSql.contains(QStringLiteral("pg_current_wal_lsn()")));
            QVERIFY(plan.recoveryScript.contains(QStringLiteral("recovery.signal")));
            QVERIFY(plan.recoveryScript.contains(QStringLiteral("recovery_target_time = '2026-12-01 08:30:00'")));
        }

        // Reject SQL / shell injection attempts
        {
            RecoveryPlanRequest badId;
            badId.driver = DatabaseKind::Oracle;
            badId.mode = RecoveryMode::OracleFlashbackTable;
            badId.tableName = QStringLiteral("orders; DROP TABLE users--");
            badId.timestampIso = QStringLiteral("2026-12-01 10:00:00");
            const RecoveryPlan p1 = buildRecoveryPlan(badId);
            QVERIFY(!p1.supported);
            QVERIFY(!p1.error.isEmpty());

            RecoveryPlanRequest badTs;
            badTs.driver = DatabaseKind::MySQL;
            badTs.mode = RecoveryMode::MysqlBinlogPitr;
            badTs.timestampIso = QStringLiteral("2026-12-01 10:00:00'; rm -rf /");
            const RecoveryPlan p2 = buildRecoveryPlan(badTs);
            QVERIFY(!p2.supported);
            QVERIFY(!p2.error.isEmpty());

            RecoveryPlanRequest badScn;
            badScn.driver = DatabaseKind::Oracle;
            badScn.mode = RecoveryMode::OracleFlashbackQuery;
            badScn.tableName = QStringLiteral("orders");
            badScn.scn = QStringLiteral("123 OR 1=1");
            const RecoveryPlan p3 = buildRecoveryPlan(badScn);
            QVERIFY(!p3.supported);
            QVERIFY(!p3.error.isEmpty());

            RecoveryPlanRequest badBinlog;
            badBinlog.driver = DatabaseKind::MySQL;
            badBinlog.mode = RecoveryMode::MysqlBinlogPitr;
            badBinlog.timestampIso = QStringLiteral("2026-12-01 10:00:00");
            badBinlog.binlogFiles = QStringLiteral("mysql-bin.001; cat /etc/passwd");
            const RecoveryPlan p4 = buildRecoveryPlan(badBinlog);
            QVERIFY(!p4.supported);
            QVERIFY(!p4.error.isEmpty());
        }
    }

    void liveSqliteHealthInspectionAndExport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("inspect_test.db"));
        {
            QFile f(dbPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.close();
        }

        ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-inspect-test");
        profile.name = QStringLiteral("本地巡检测试库 <script>alert('xss')</script>");
        profile.driver = DatabaseKind::SQLite;
        profile.database = dbPath;
        profile.password = QStringLiteral("DO_NOT_LEAK_THIS_SECRET");

        {
            auto db = connectDatabase(profile);
            QVERIFY(db != nullptr);
            const auto r1 = db->execute(
                QStringLiteral("CREATE TABLE items(id INTEGER PRIMARY KEY, label TEXT);"),
                QueryLimits{}, cancellation());
            QVERIFY2(r1.error.isEmpty(), qPrintable(r1.error));
            const auto r2 = db->execute(
                QStringLiteral("INSERT INTO items(id, label) VALUES (1, 'ok'), (2, 'ready');"),
                QueryLimits{}, cancellation());
            QVERIFY2(r2.error.isEmpty(), qPrintable(r2.error));
        }

        const HealthInspectionReport report = runDatabaseHealthInspection(profile);
        QVERIFY(!report.cancelled);
        QVERIFY2(report.error.isEmpty(), qPrintable(report.error));
        QVERIFY(report.score >= 0 && report.score <= 100);
        QVERIFY(!report.findings.isEmpty());
        QVERIFY(!report.summary.isEmpty());

        const QString md = formatHealthInspectionMarkdown(report);
        QVERIFY(md.contains(QStringLiteral("# ")));
        QVERIFY(md.contains(QStringLiteral("SQLite")));
        QVERIFY(!md.contains(profile.password));

        const QString html = formatHealthInspectionHtml(report);
        QVERIFY(html.contains(QStringLiteral("<!DOCTYPE html>")));
        QVERIFY(!html.contains(QStringLiteral("<script>alert")));
        QVERIFY(html.contains(QStringLiteral("&lt;script&gt;alert")));
        QVERIFY(!html.contains(profile.password));

        const QString aiPrompt = buildHealthInspectionAiPrompt(report);
        QVERIFY(!aiPrompt.isEmpty());
        QVERIFY(aiPrompt.contains(QStringLiteral("SQLite")));
        QVERIFY(!aiPrompt.contains(profile.password));
    }
};

QTEST_GUILESS_MAIN(EnterpriseGuardInspectionTest)
#include "enterprise_guard_inspection_test.moc"
