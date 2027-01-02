// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "memory_monitor_dialog.hpp"
#include "quesail/chrome_trace.hpp"
#include "quesail/database.hpp"
#include "quesail/fault_injection.hpp"
#include "quesail/local_store.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/query_instrumentation.hpp"
#include "quesail/query_service.hpp"
#include "quesail/routine_coverage.hpp"
#include "ui_perf_monitor.hpp"

#include <QCheckBox>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtTest>

using namespace quesail;

namespace {

ConnectionProfile makeTempSqliteProfile(const QString &dbPath) {
    QFile f(dbPath);
    if (!f.exists() && f.open(QIODevice::WriteOnly))
        f.close();
    ConnectionProfile p;
    p.id = QStringLiteral("inst-sqlite-test");
    p.name = QStringLiteral("Inst Test DB");
    p.driver = DatabaseKind::SQLite;
    p.database = dbPath;
    return p;
}

} // namespace

class InstrumentationSuiteTest final : public QObject {
    Q_OBJECT

private slots:
    void chromeTraceRecordsOperationAndSlowEventsAndExportsPerfettoJson() {
        clearChromeTraceEvents();
        setChromeTraceEnabled(true);
        auto &perf = ui::UiPerfMonitor::instance();
        perf.reset();
        perf.setStartupReport(QStringLiteral(
            "Quesail 0.67.0 | 2027-01-02T00:00:00.000Z\n"
            "stage\telapsed_ms\ttotal_ms\n"
            "qt_application\t12.50\t12.50\n"
            "main_window\t30.00\t42.50\n"));

        {
            const OperationTimer op(TimedOperation::SqlAnalyze);
            QTest::qWait(5);
        }
        perf.recordSlowEvent(int(QEvent::MouseButtonPress),
                             QStringLiteral("testButton"),
                             QStringLiteral("QToolButton"),
                             chromeTraceNowUs(),
                             45000);

        const QByteArray jsonBytes = perf.exportPerfettoTraceJson();
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
        QCOMPARE(err.error, QJsonParseError::NoError);
        QVERIFY(doc.isObject());
        const QJsonArray events = doc.object().value(QStringLiteral("traceEvents")).toArray();
        QVERIFY(!events.isEmpty());

        bool sawStartup = false;
        bool sawOp = false;
        bool sawSlowUi = false;
        for (const QJsonValue &val : events) {
            const QJsonObject obj = val.toObject();
            const QString cat = obj.value(QStringLiteral("cat")).toString();
            if (cat == QLatin1String("startup") &&
                obj.value(QStringLiteral("name")).toString() == QLatin1String("qt_application")) {
                sawStartup = true;
            } else if ((cat == QLatin1String("ui.op") || cat == QLatin1String("worker.op")) &&
                       obj.value(QStringLiteral("name")).toString() == QLatin1String("sql_analyze")) {
                sawOp = true;
            } else if (cat == QLatin1String("ui.event") &&
                       obj.value(QStringLiteral("name")).toString().contains(QStringLiteral("testButton"))) {
                sawSlowUi = true;
            }
        }
        QVERIFY(sawStartup);
        QVERIFY(sawOp);
        QVERIFY(sawSlowUi);

        // Verify MemoryMonitorDialog exposes slow-event attribution toggle, table, and export button.
        MemoryMonitorDialog dlg(
            [] { return WorkspaceMemorySnapshot{}; },
            [] { return QString(); },
            [] { return QString(); });
        auto *traceCheck = dlg.findChild<QCheckBox *>(QStringLiteral("slowEventTraceCheck"));
        auto *exportBtn = dlg.findChild<QToolButton *>(QStringLiteral("exportPerfettoTraceButton"));
        auto *slowTable = dlg.findChild<QTableWidget *>(QStringLiteral("uiSlowEventsTable"));
        QVERIFY(traceCheck != nullptr && exportBtn != nullptr && slowTable != nullptr);
        QVERIFY(slowTable->rowCount() >= 1);

        const bool prevEnabled = perf.isSlowEventTracingEnabled();
        traceCheck->setChecked(!prevEnabled);
        QCOMPARE(perf.isSlowEventTracingEnabled(), !prevEnabled);
        traceCheck->setChecked(prevEnabled);
        QCOMPARE(perf.isSlowEventTracingEnabled(), prevEnabled);
    }

    void sqlTraceCommentInjectionPreservesHintsAndWiresThroughQueryService() {
        SqlTraceContextConfig cfg;
        cfg.enabled = true;
        cfg.connectionName = QStringLiteral("prod*/'db\nline2");
        cfg.tabLabel = QStringLiteral("orders--tab");

        const QString oracleSql = QStringLiteral("SELECT /*+ INDEX(t idx_a) */ id FROM t WHERE id = 1;");
        const auto inj = injectSqlTraceComment(oracleSql, DatabaseKind::Oracle, cfg);
        QVERIFY(inj.injected);
        QVERIFY(inj.sql.startsWith(QStringLiteral("SELECT /*+ INDEX(t idx_a) */ id FROM t WHERE id = 1 /*")));
        QVERIFY(inj.sql.endsWith(QStringLiteral("*/;")));
        QVERIFY(!inj.sql.contains(QLatin1Char('\n')));
        QVERIFY(inj.sql.contains(QStringLiteral("traceparent='00-")));
        QRegularExpression traceparentRe(QStringLiteral("^00-[0-9a-f]{32}-[0-9a-f]{16}-01$"));
        QVERIFY(traceparentRe.match(inj.traceparent).hasMatch());

        // Non-SQL command/NoSQL engines are untouched.
        const auto redisInj = injectSqlTraceComment(QStringLiteral("GET foo"), DatabaseKind::Redis, cfg);
        QVERIFY(!redisInj.injected);
        QCOMPARE(redisInj.sql, QStringLiteral("GET foo"));

        // Live SQLite QueryService execution wires traceId/traceparent back to QueryOutcome and QueryResult.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = tmp.filePath(QStringLiteral("trace.sqlite"));
        const ConnectionProfile profile = makeTempSqliteProfile(dbPath);
        QueryService svc;
        QueryExecutionOptions opts;
        opts.traceContext = cfg;
        QSignalSpy spy(&svc, &QueryService::completed);
        QVERIFY(svc.run(profile, QStringLiteral("SELECT 42 AS answer;"), QueryLimits(), opts));
        QTRY_COMPARE_WITH_TIMEOUT(spy.size(), 1, 5000);
        const auto outcome = spy.first().first().value<QueryOutcome>();
        QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
        QCOMPARE(outcome.result.rows.size(), 1);
        QCOMPARE(outcome.result.rows.at(0).at(0).toInt(), 42);
        QVERIFY(!outcome.traceId.isEmpty());
        QVERIFY(traceparentRe.match(outcome.traceparent).hasMatch());
        QCOMPARE(outcome.result.traceId, outcome.traceId);
    }

    void driverSixStageTimingBreakdownPopulatedOnSqliteQuery() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dbPath = tmp.filePath(QStringLiteral("stages.sqlite"));
        const ConnectionProfile profile = makeTempSqliteProfile(dbPath);
        QueryService svc;
        QSignalSpy spy(&svc, &QueryService::completed);

        QVERIFY(svc.run(profile, QStringLiteral("CREATE TABLE t(id INTEGER); INSERT INTO t VALUES (1),(2),(3);"),
                        QueryLimits(), QueryExecutionOptions()));
        QTRY_COMPARE_WITH_TIMEOUT(spy.size(), 1, 5000);
        spy.clear();

        QVERIFY(svc.run(profile, QStringLiteral("SELECT id FROM t ORDER BY id;"),
                        QueryLimits(), QueryExecutionOptions()));
        QTRY_COMPARE_WITH_TIMEOUT(spy.size(), 1, 5000);
        const auto outcome = spy.first().first().value<QueryOutcome>();
        QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
        QCOMPARE(outcome.result.rows.size(), 3);
        const auto &st = outcome.result.stageTimings;
        QVERIFY(st.hasAnyStage());
        QVERIFY(st.connectUs >= 0);
        QVERIFY(st.prepareUs >= 0);
        QVERIFY(st.executeUs >= 0);
        QVERIFY(st.firstRowUs >= 0);
        QVERIFY(st.fetchUs >= 0);
        QVERIFY(st.decodeUs >= 0);
        QVERIFY(st.totalUs >= 0);
        QVERIFY(!st.formatCompactSummary().isEmpty());
    }

    void scopedFaultInjectionTriggersAndCleansUpCleanly() {
        QVERIFY(faultInjectionCompiledIn());
        clearAllFaultRules();
        QVERIFY(!hasActiveFaultRules());

        // Test skipHits and maxTriggers semantics.
        {
            FaultRule rule;
            rule.point = QStringLiteral("unit.skip");
            rule.action = FaultAction::FailWithError;
            rule.errorMessage = QStringLiteral("boom");
            rule.skipHits = 1;
            rule.maxTriggers = 1;
            ScopedFaultRule scoped(rule);
            QVERIFY(hasActiveFaultRules());
            QVERIFY(!evaluateFaultPoint("unit.skip").triggered());
            const auto hit = evaluateFaultPoint("unit.skip");
            QVERIFY(hit.triggered());
            QCOMPARE(hit.errorMessage, QStringLiteral("boom"));
            QVERIFY(!evaluateFaultPoint("unit.skip").triggered());
        }
        QVERIFY(!hasActiveFaultRules());

        // Test LocalStore::putDocument ReturnBusy injection.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        LocalStore store(tmp.filePath(QStringLiteral("store.sqlite")));
        {
            FaultRule rule;
            rule.point = QStringLiteral("local_store.before_write");
            rule.action = FaultAction::ReturnBusy;
            rule.errorMessage = QStringLiteral("simulated SQLITE_BUSY");
            ScopedFaultRule scoped(rule);
            bool threw = false;
            try {
                store.putDocument(QStringLiteral("k1"), QByteArray("{}"));
            } catch (const std::exception &ex) {
                threw = QString::fromUtf8(ex.what()).contains(QStringLiteral("simulated SQLITE_BUSY"));
            }
            QVERIFY(threw);
        }
        store.putDocument(QStringLiteral("k1"), QByteArray("{\"ok\":true}"));
        QCOMPARE(store.document(QStringLiteral("k1")).value_or(QByteArray()), QByteArray("{\"ok\":true}"));

        // Test QueryService query.before_execute FailWithError and Cancel.
        const ConnectionProfile profile = makeTempSqliteProfile(tmp.filePath(QStringLiteral("fault.sqlite")));
        QueryService svc;
        QSignalSpy spy(&svc, &QueryService::completed);
        {
            FaultRule rule;
            rule.point = QStringLiteral("query.before_execute");
            rule.action = FaultAction::FailWithError;
            rule.errorMessage = QStringLiteral("simulated query drop");
            ScopedFaultRule scoped(rule);
            QVERIFY(svc.run(profile, QStringLiteral("SELECT 1;"), QueryLimits(), QueryExecutionOptions()));
            QTRY_COMPARE_WITH_TIMEOUT(spy.size(), 1, 5000);
            const auto out = spy.first().first().value<QueryOutcome>();
            QVERIFY2(out.result.error.contains(QStringLiteral("simulated query drop")), qPrintable(out.result.error));
        }
        spy.clear();
        {
            FaultRule rule;
            rule.point = QStringLiteral("query.before_execute");
            rule.action = FaultAction::Cancel;
            ScopedFaultRule scoped(rule);
            QVERIFY(svc.run(profile, QStringLiteral("SELECT 1;"), QueryLimits(), QueryExecutionOptions()));
            QTRY_COMPARE_WITH_TIMEOUT(spy.size(), 1, 5000);
            const auto out = spy.first().first().value<QueryOutcome>();
            QVERIFY(out.result.cancelled);
        }
    }

    void routineCoverageSummaryAndLcovExport() {
        DebugStart ds;
        QVERIFY(!ds.coverageOnly);
        ds.coverageOnly = true;
        QVERIFY(ds.coverageOnly);

        DebugSnapshot snap;
        snap.routine = QStringLiteral("calc_bonus");
        snap.schema = QStringLiteral("hr");
        snap.sourceKey = QStringLiteral("hr.calc_bonus");
        snap.executableLines = QSet<int>{10, 12, 15, 20};
        snap.lineStats.insert(10, DebugLineProfile{1, 100});
        snap.lineStats.insert(12, DebugLineProfile{5, 900});
        snap.lineStats.insert(15, DebugLineProfile{0, 0});

        const auto summary = computeRoutineCoverage(snap, 1);
        QCOMPARE(summary.totalExecutableLines, 4);
        QCOMPARE(summary.coveredLines, 2);
        QCOMPARE(summary.uncoveredLines, 2);
        QVERIFY(qAbs(summary.coveragePercent - 50.0) < 0.01);
        QCOMPARE(summary.totalHits, qint64(6));
        QCOMPARE(summary.totalMicros, qint64(1000));
        QCOMPARE(summary.hotLines.size(), 1);
        QCOMPARE(summary.hotLines.at(0).line, 12);

        const QString report = formatRoutineCoverageReport(summary);
        QVERIFY(report.contains(QStringLiteral("hr.calc_bonus")));
        QVERIFY(report.contains(QStringLiteral("50.0%")));

        const QByteArray lcov = exportRoutineCoverageLcov(summary);
        QVERIFY(lcov.contains("SF:hr.calc_bonus\n"));
        QVERIFY(lcov.contains("DA:10,1\n"));
        QVERIFY(lcov.contains("DA:12,5\n"));
        QVERIFY(lcov.contains("DA:15,0\n"));
        QVERIFY(lcov.contains("DA:20,0\n"));
        QVERIFY(lcov.contains("LF:4\n"));
        QVERIFY(lcov.contains("LH:2\n"));
        QVERIFY(lcov.contains("end_of_record\n"));

        const QJsonDocument jsonDoc = QJsonDocument::fromJson(exportRoutineCoverageJson(summary));
        QVERIFY(jsonDoc.isObject());
        QCOMPARE(jsonDoc.object().value(QStringLiteral("coveredLines")).toInt(), 2);
        QCOMPARE(jsonDoc.object().value(QStringLiteral("uncoveredLines")).toInt(), 2);
    }
};

QTEST_MAIN(InstrumentationSuiteTest)
#include "instrumentation_suite_test.moc"
