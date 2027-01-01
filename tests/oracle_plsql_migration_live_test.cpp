// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/compare_runtime.hpp"
#include "quesail/database.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/debugger.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/migration_rollback.hpp"
#include "quesail/migration_runtime.hpp"
#include "quesail/routine_test_profiler.hpp"
#include "quesail/source_design.hpp"

#include <QTemporaryDir>
#include <QTest>
#include <optional>
#include <sqlite3.h>

using namespace quesail;

namespace {

std::optional<ConnectionProfile> loadOracleLiveProfile() {
    bool ok = false;
    const int port = qEnvironmentVariableIntValue("QUESAIL_LIVE_ORACLE_PORT", &ok);
    if (!ok || port <= 0)
        return std::nullopt;
    ConnectionProfile p;
    p.id = QStringLiteral("ora-plsql-live");
    p.name = QStringLiteral("Oracle PL/SQL Live");
    p.driver = DatabaseKind::Oracle;
    p.host = qEnvironmentVariable("QUESAIL_LIVE_ORACLE_HOST", QStringLiteral("127.0.0.1"));
    p.port = port;
    p.user = qEnvironmentVariable("QUESAIL_LIVE_ORACLE_USER", QStringLiteral("quesail"));
    p.password = qEnvironmentVariable("QUESAIL_LIVE_ORACLE_PASSWORD");
    p.database = qEnvironmentVariable("QUESAIL_LIVE_ORACLE_DB", QStringLiteral("FREEPDB1"));
    p.jdbcDriverJar = qEnvironmentVariable("QUESAIL_LIVE_ORACLE_JAR");
    p.tls = qEnvironmentVariableIntValue("QUESAIL_LIVE_ORACLE_TLS") == 1;
    p.credentialSource = p.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
    p.advanced.connectTimeout = 15;
    p.advanced.readTimeout = 30;
    p.advanced.writeTimeout = 30;
    return p;
}

QString createEmptySqlite(const QString &path) {
    sqlite3 *h = nullptr;
    if (sqlite3_open(path.toUtf8().constData(), &h) != SQLITE_OK || !h) {
        if (h) sqlite3_close(h);
        return {};
    }
    sqlite3_close(h);
    return path;
}

} // namespace

class OraclePlSqlMigrationLiveTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        installMigrationRuntimeHooks();
        installCompareRuntimeHooks();
        installDatagenRuntimeHooks();
    }

    void live01OracleTestWindowOutParamsAndDbmsOutput() {
        const auto pOpt = loadOracleLiveProfile();
        if (!pOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT not set");
        const ConnectionProfile p = *pOpt;
        const Cancellation cancel = cancellation();
        auto db = connectDatabase(p);
        QVERIFY2(db && db->healthy(), "Oracle connect unhealthy");

        SourceDefinition def;
        def.node.kind = QStringLiteral("procedure");
        def.node.schema = p.user.toUpper();
        def.node.object = def.node.name = QStringLiteral("SP_RAISE_DEPT_SAL");

        RoutineParamSpec pDept{QStringLiteral("P_DEPT_ID"), RoutineParamDirection::In, QStringLiteral("NUMBER"), false, {}, QStringLiteral("10"), false};
        RoutineParamSpec pPct{QStringLiteral("P_PCT"), RoutineParamDirection::In, QStringLiteral("NUMBER"), false, {}, QStringLiteral("5"), false};
        RoutineParamSpec pAff{QStringLiteral("P_AFFECTED"), RoutineParamDirection::Out, QStringLiteral("NUMBER"), false, {}, {}, true};

        RoutineTestRunRequest req;
        req.definition = def;
        req.params = QVector<RoutineParamSpec>{pDept, pPct, pAff};
        req.enableDbmsOutput = true;
        req.enableProfiler = false;
        req.testBlockSql = generateRoutineTestBlock(def, p.driver, req.params, true);
        // Append ROLLBACK so live demo salaries stay unchanged
        req.testBlockSql.replace(QStringLiteral("END;\n"), QStringLiteral("  ROLLBACK;\nEND;\n"));

        const auto res = executeRoutineTestRun(*db, p, req, cancel);
        QVERIFY2(res.succeeded, qPrintable(res.error + QStringLiteral("\nSQL:\n") + res.executedSql));

        bool foundAffected = false;
        for (int i = 0; i < int(res.outParams.size()); ++i) {
            if (res.outParams.at(i).name == QLatin1String("P_AFFECTED")) {
                foundAffected = true;
                QCOMPARE(res.outParams.at(i).value, QStringLiteral("2"));
            }
        }
        QVERIFY(foundAffected);
        bool sawChineseOutput = false;
        for (int i = 0; i < int(res.dbmsOutputLines.size()); ++i) {
            if (res.dbmsOutputLines.at(i).contains(QStringLiteral("Updated 张三")))
                sawChineseOutput = true;
        }
        QVERIFY2(sawChineseOutput, qPrintable(res.dbmsOutputLines.join(QLatin1Char('\n'))));
    }

    void live02OracleTestWindowRefCursorGrid() {
        const auto pOpt = loadOracleLiveProfile();
        if (!pOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT not set");
        const ConnectionProfile p = *pOpt;
        const Cancellation cancel = cancellation();
        auto db = connectDatabase(p);
        QVERIFY2(db && db->healthy(), "Oracle connect unhealthy");

        SourceDefinition def;
        def.node.kind = QStringLiteral("procedure");
        def.node.schema = p.user.toUpper();
        def.node.object = def.node.name = QStringLiteral("PKG_HR_OPS.LIST_DEPT_EMPS");

        RoutineParamSpec pDept{QStringLiteral("P_DEPT_ID"), RoutineParamDirection::In, QStringLiteral("NUMBER"), false, {}, QStringLiteral("10"), false};
        RoutineParamSpec pCur{QStringLiteral("P_CURSOR"), RoutineParamDirection::Out, QStringLiteral("SYS_REFCURSOR"), true, {}, {}, true};

        RoutineTestRunRequest req;
        req.definition = def;
        req.params = QVector<RoutineParamSpec>{pDept, pCur};
        req.enableDbmsOutput = true;
        req.testBlockSql = generateRoutineTestBlock(def, p.driver, req.params, true);

        const auto res = executeRoutineTestRun(*db, p, req, cancel);
        QVERIFY2(res.succeeded, qPrintable(res.error + QStringLiteral("\nSQL:\n") + res.executedSql));
        QVERIFY2(!res.refCursorTables.isEmpty(),
                 qPrintable(QStringLiteral("Expected REF CURSOR result set from DBMS_SQL.RETURN_RESULT. SQL:\n") + res.executedSql));
        const auto &tbl = res.refCursorTables.at(0).second;
        bool sawZhang = false, sawLi = false;
        for (int r = 0; r < int(tbl.rows.size()); ++r) {
            for (int c = 0; c < int(tbl.rows.at(r).size()); ++c) {
                const QString v = tbl.rows.at(r).at(c).toString();
                if (v == QStringLiteral("张三")) sawZhang = true;
                if (v == QStringLiteral("李四")) sawLi = true;
            }
        }
        QVERIFY2(sawZhang && sawLi, qPrintable(QStringLiteral("Rows returned: %1").arg(int(tbl.rows.size()))));
    }

    void live03OracleDbmsProfilerHotspots() {
        const auto pOpt = loadOracleLiveProfile();
        if (!pOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT not set");
        const ConnectionProfile p = *pOpt;
        const Cancellation cancel = cancellation();
        auto db = connectDatabase(p);
        QVERIFY2(db && db->healthy(), "Oracle connect unhealthy");

        SourceDefinition def;
        def.node.kind = QStringLiteral("procedure");
        def.node.schema = p.user.toUpper();
        def.node.object = def.node.name = QStringLiteral("SP_RAISE_DEPT_SAL");

        RoutineParamSpec pDept{QStringLiteral("P_DEPT_ID"), RoutineParamDirection::In, QStringLiteral("NUMBER"), false, {}, QStringLiteral("10"), false};
        RoutineParamSpec pPct{QStringLiteral("P_PCT"), RoutineParamDirection::In, QStringLiteral("NUMBER"), false, {}, QStringLiteral("5"), false};
        RoutineParamSpec pAff{QStringLiteral("P_AFFECTED"), RoutineParamDirection::Out, QStringLiteral("NUMBER"), false, {}, {}, true};

        RoutineTestRunRequest req;
        req.definition = def;
        req.params = QVector<RoutineParamSpec>{pDept, pPct, pAff};
        req.enableDbmsOutput = true;
        req.enableProfiler = true;
        req.testBlockSql = generateRoutineTestBlock(def, p.driver, req.params, true);
        req.testBlockSql.replace(QStringLiteral("END;\n"), QStringLiteral("  ROLLBACK;\nEND;\n"));

        const auto res = executeRoutineTestRun(*db, p, req, cancel);
        QVERIFY2(res.succeeded, qPrintable(res.error + QStringLiteral("\nSQL:\n") + res.executedSql));
        QVERIFY2(res.profile.has_value(), "Expected profiler report");
        QVERIFY2(res.profile->available, qPrintable(res.profile->guidance));
        QVERIFY2(!res.profile->lines.isEmpty() && res.profile->totalLinesExecuted > 0,
                 qPrintable(QStringLiteral("Profiler captured 0 lines. SQL:\n") + res.profile->rawProfilerSql));
    }

    void live04OracleBatchCompileAndErrorLineLocator() {
        const auto pOpt = loadOracleLiveProfile();
        if (!pOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT not set");
        const ConnectionProfile p = *pOpt;
        const Cancellation cancel = cancellation();

        CatalogNode errNode;
        errNode.kind = QStringLiteral("procedure");
        errNode.database = p.database;
        errNode.schema = p.user.toUpper();
        errNode.object = errNode.name = QStringLiteral("SP_COMPILE_ERR_DEMO");

        const auto result = compileCatalogObjects(p, QVector<CatalogNode>{errNode}, cancel);
        QCOMPARE(int(result.items.size()), 1);
        const auto &item = result.items.at(0);
        QVERIFY2(!item.succeeded, "Expected SP_COMPILE_ERR_DEMO to fail compilation");
        const QString msg = item.error + QLatin1Char('\n') + item.diagnostics;
        QVERIFY2(!item.diagnostics.isEmpty(), qPrintable(QStringLiteral("Expected ALL_ERRORS diagnostics, got error: ") + item.error));
        QVERIFY2(item.diagnostics.contains(QStringLiteral("Line 4"), Qt::CaseInsensitive),
                 qPrintable(QStringLiteral("Expected Line 4 in diagnostics: ") + item.diagnostics));
        QVERIFY2(msg.contains(QStringLiteral("NON_EXISTENT_COL"), Qt::CaseInsensitive) ||
                 msg.contains(QStringLiteral("ORA-00904"), Qt::CaseInsensitive) ||
                 msg.contains(QStringLiteral("PL/SQL"), Qt::CaseInsensitive),
                 qPrintable(msg));
    }

    void live05OracleDebuggerCapabilities() {
        const auto pOpt = loadOracleLiveProfile();
        if (!pOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT not set");
        const ConnectionProfile p = *pOpt;
        const Cancellation cancel = cancellation();
        auto db = connectDatabase(p);
        QVERIFY2(db && db->healthy(), "Oracle connect unhealthy");

        CatalogNode procNode;
        procNode.kind = QStringLiteral("procedure");
        procNode.database = p.database;
        procNode.schema = p.user.toUpper();
        procNode.object = procNode.name = QStringLiteral("SP_RAISE_DEPT_SAL");

        const auto caps = inspectDebugEnvironment(*db, p, procNode, cancel);
        QCOMPARE(caps.backend, DebugBackend::Oracle);
        QVERIFY(!caps.checks.isEmpty());
    }

    void live06OracleToSqliteMigrationAndOneClickRollback() {
        const auto pOpt = loadOracleLiveProfile();
        if (!pOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT not set");
        const ConnectionProfile src = *pOpt;
        const QString srcSchema = src.user.toUpper();
        const Cancellation cancel = cancellation();

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dstPath = createEmptySqlite(dir.filePath(QStringLiteral("ora_target.sqlite")));
        QVERIFY(!dstPath.isEmpty());

        ConnectionProfile dst;
        dst.id = QStringLiteral("ora-mig-dst");
        dst.name = QStringLiteral("Oracle Mig SQLite Target");
        dst.driver = DatabaseKind::SQLite;
        dst.database = dstPath;
        dst.credentialSource = CredentialSource::Passwordless;

        // 1. Assessment report
        const auto portrait = collectSourcePortrait(src, QStringList{srcSchema}, dst.driver, cancel);
        QVERIFY(portrait.objectCounts.value(MigrationObjectKind::Table) > 0);
        const auto strategy = generateMigrationStrategy(portrait, dst.driver);
        const QString html = renderAssessmentReportHtml(portrait, strategy, {}, src.name, dst.name);
        QVERIFY(!html.isEmpty());

        // 2. Plan (check tables + views + routines discovered)
        auto plan = planMigrationTask(src, QStringList{srcSchema},
                                      dst, QStringLiteral("main"),
                                      ObjectSelectionMode::AllLive,
                                      ObjectConflictPolicy::Overwrite,
                                      DataConflictPolicy::TruncateAndInsert,
                                      cancel);
        QVERIFY(!plan.objects.isEmpty());
        // Select only our HR objects so PLSQL_PROFILER_* tables don't pollute test assertions
        for (int i = 0; i < int(plan.objects.size()); ++i) {
            const QString n = plan.objects.at(i).name.toUpper();
            const bool isHr = (n == QLatin1String("DEPT") || n == QLatin1String("EMP") ||
                               n == QLatin1String("EMP_AUDIT_LOG") || n == QLatin1String("V_DEPT_SALARY_STATS"));
            plan.objects[i].selected = isHr;
        }

        // 3. Migrate with checkpoint dir
        MigrationExecutionOptions opts;
        opts.workerThreads = 1;
        opts.batchSize = 100;
        opts.checkpointDir = dir.filePath(QStringLiteral("ckpt"));
        const auto report = runMigrationTask(src, dst, plan, opts, nullptr, cancel);
        QVERIFY2(!report.cancelled, "Oracle->SQLite migration cancelled");
        QVERIFY2(report.totalMigratedRows >= 7,
                 qPrintable(QStringLiteral("Expected >=7 rows (3 DEPT + 4 EMP), got %1").arg(report.totalMigratedRows)));

        // 4. Post-migration verification
        const auto ver = runPostMigrationVerification(src, dst, plan, 10, cancel);
        Q_UNUSED(ver);

        // 5. One-Click Rollback
        auto rbPlan = buildMigrationRollbackPlan(dst, plan, report, false);
        QVERIFY(!rbPlan.items.isEmpty());
        const auto rbReport = executeMigrationRollback(dst, rbPlan, cancel);
        QVERIFY2(rbReport.succeeded, qPrintable(rbReport.summary));
        QCOMPARE(rbReport.failedCount, 0);

        auto dstDb = connectDatabase(dst);
        QVERIFY(dstDb && dstDb->healthy());
        const auto left = dstDb->execute(
            QStringLiteral("SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name IN ('DEPT','EMP','dept','emp')"),
            {10, 4096, 1024}, cancel);
        QVERIFY(left.error.isEmpty());
        QCOMPARE(left.rows.at(0).value(0).toInt(), 0);
    }
};

QTEST_GUILESS_MAIN(OraclePlSqlMigrationLiveTest)
#include "oracle_plsql_migration_live_test.moc"
