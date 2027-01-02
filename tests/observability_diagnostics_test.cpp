#include "memory_monitor_dialog.hpp"
#include "perf_status_badge.hpp"
#include "quesail/app_logger.hpp"
#include "quesail/diagnostic_bundle.hpp"
#include "quesail/memory_diagnostics.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/session_sentinel.hpp"
#include "theme_style.hpp"
#include "ui_hang_watchdog.hpp"
#include "unclean_exit_banner.hpp"

#include <QApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <cstring>

class ObservabilityDiagnosticsTest final : public QObject {
    Q_OBJECT

private slots:
    void asyncLoggerBatchesFlushesRotatesAndRedacts() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString logDir = dir.filePath(QStringLiteral("logs"));
        quesail::clearRedactedSecrets();
        quesail::registerRedactedSecret(QStringLiteral("SuperSecretToken987654"));
        QVERIFY(quesail::configureAppLogger(logDir, 4096, 3));
        quesail::setLogLevel(quesail::LogLevel::Debug);

        quesail::logMessage(quesail::LogLevel::Info, QStringLiteral("perf"),
                            QStringLiteral("Connecting postgres://alice:DbPass123@db.local/app token=SuperSecretToken987654"));
        quesail::logMessage(quesail::LogLevel::Error, QStringLiteral("crash"),
                            QStringLiteral("Fatal error with Bearer abcdef1234567890"));
        quesail::flushAppLogger();

        const QString text = quesail::readRecentAppLogText();
        QVERIFY(text.contains(QStringLiteral("[INFO]")));
        QVERIFY(text.contains(QStringLiteral("[ERROR]")));
        QVERIFY(text.contains(QStringLiteral("[tid=")));
        QVERIFY(!text.contains(QStringLiteral("DbPass123")));
        QVERIFY(!text.contains(QStringLiteral("SuperSecretToken987654")));
        QVERIFY(!text.contains(QStringLiteral("abcdef1234567890")));
        quesail::shutdownAppLogger();
        quesail::clearRedactedSecrets();
    }

    void operationTimingConfigAggregatesAndBreadcrumbs() {
        quesail::clearOperationTimings();
        quesail::clearBreadcrumbs();
        quesail::clearCrashBreadcrumbs();

        quesail::setOperationLoggingEnabled(false);
        quesail::setOperationLogThresholdMs(50);
        quesail::recordOperationTiming(quesail::TimedOperation::SwitchScriptRepo, 250, QStringLiteral("disabled_check"));
        QCOMPARE(int(quesail::recentOperationTimings().size()), 0);

        quesail::setOperationLoggingEnabled(true);
        quesail::recordOperationTiming(quesail::TimedOperation::SwitchScriptRepo, 20, QStringLiteral("below_threshold"));
        QCOMPARE(int(quesail::recentOperationTimings().size()), 0);

        quesail::recordOperationTiming(quesail::TimedOperation::SwitchScriptRepo, 80, QStringLiteral("entries=120"));
        quesail::recordOperationTiming(quesail::TimedOperation::SwitchScriptRepo, 160, QStringLiteral("entries=340"));
        quesail::recordOperationTiming(quesail::TimedOperation::SwitchScriptRepo, 240, QStringLiteral("entries=500"));
        quesail::recordOperationTiming(quesail::TimedOperation::ResultGridRender, 110, QStringLiteral("rows=1000"));

        const auto entries = quesail::recentOperationTimings();
        QCOMPARE(int(entries.size()), 4);
        QCOMPARE(entries.first().operation, QStringLiteral("result_grid_render"));
        QCOMPARE(entries.first().context, QStringLiteral("rows=1000"));

        const auto aggs = quesail::aggregateOperationTimings();
        QCOMPARE(int(aggs.size()), 2);
        QCOMPARE(aggs.first().operation, QStringLiteral("switch_script_repo"));
        QCOMPARE(aggs.first().count, 3);
        QCOMPARE(aggs.first().p50Ms, qint64(160));
        QCOMPARE(aggs.first().maxMs, qint64(240));

        const auto snap = quesail::operationLogSnapshot();
        quesail::clearOperationTimings();
        quesail::restoreOperationLog(snap.text);
        QCOMPARE(int(quesail::recentOperationTimings().size()), 4);

        for (int i = 0; i < 140; ++i)
            quesail::recordBreadcrumb(QStringLiteral("ui"), QStringLiteral("step"), QStringLiteral("n=%1").arg(i));
        const auto bcs = quesail::recentBreadcrumbs(200);
        QCOMPARE(int(bcs.size()), quesail::operationBreadcrumbMaxEntries);
        QCOMPARE(bcs.last().detail, QStringLiteral("n=139"));

        quesail::setOperationLogThresholdMs(100);
    }

    void sessionSentinelDetectsUncleanExitCrashAndSafeMode() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dataDir = dir.path();

        const auto first = quesail::inspectAndBeginSessionSentinel(dataDir, QStringLiteral("0.67.0-dev"), 999991);
        QVERIFY(!first.hadPreviousUncleanExit);
        QVERIFY(!first.safeModeRecommended);

        // Simulate abrupt death #1 (no clean exit, dead PID).
        const auto second = quesail::inspectAndBeginSessionSentinel(dataDir, QStringLiteral("0.67.0-dev"), 999992);
        QVERIFY(second.hadPreviousUncleanExit);
        QCOMPARE(second.consecutiveQuickCrashes, 1);
        QVERIFY(!second.safeModeRecommended);

        // Simulate abrupt death #2 -> safeModeRecommended = true.
        const auto third = quesail::inspectAndBeginSessionSentinel(dataDir, QStringLiteral("0.67.0-dev"), 999993);
        QVERIFY(third.hadPreviousUncleanExit);
        QCOMPARE(third.consecutiveQuickCrashes, 2);
        QVERIFY(third.safeModeRecommended);

        // Healthy uptime resets quick-crash counter.
        quesail::markSessionSentinelHealthyUptime(dataDir);
        quesail::markSessionSentinelCleanExit(dataDir, 120, QStringLiteral("ok"));
        const auto fourth = quesail::inspectAndBeginSessionSentinel(dataDir, QStringLiteral("0.67.0-dev"), 999994);
        QVERIFY(!fourth.hadPreviousUncleanExit);
        QVERIFY(!fourth.safeModeRecommended);
        quesail::markSessionSentinelCleanExit(dataDir, 50, QStringLiteral("ok"));
    }

    void sessionSentinelCorrelatesNativeCrashReport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dataDir = dir.path();
        const QString logsDir = QDir(dataDir).filePath(QStringLiteral("logs"));
        QVERIFY(quesail::installCrashHandler(logsDir, QStringLiteral("0.67.0-dev")));
        quesail::inspectAndBeginSessionSentinel(dataDir, QStringLiteral("0.67.0-dev"), 999980);
        QVERIFY(quesail::recordUnhandledExceptionReport(
            QStringLiteral("unit_test"), QStringLiteral("std::runtime_error"), QStringLiteral("boom")));

        const auto next = quesail::inspectAndBeginSessionSentinel(dataDir, QStringLiteral("0.67.0-dev"), 999981);
        QVERIFY(next.hadPreviousUncleanExit);
        QCOMPARE(next.exitKind, quesail::PreviousExitKind::NativeCrash);
        QVERIFY(!next.crashReportPath.isEmpty());
        quesail::markSessionSentinelCleanExit(dataDir, 10, QStringLiteral("ok"));
    }

    void resourceTimelineSamplesAndSerializes() {
        quesail::clearResourceSamples();
        const auto s1 = quesail::sampleProcessResource(12, 58.0);
        quesail::recordResourceSample(s1);
        QTest::qWait(20);
        const auto s2 = quesail::sampleProcessResource(24, 45.0);
        quesail::recordResourceSample(s2);

        const auto list = quesail::recentResourceSamples(10);
        QCOMPARE(int(list.size()), 2);
        QVERIFY(list.last().timestampMs >= list.first().timestampMs);
        const QString json = quesail::resourceTimelineJson(10);
        const auto doc = QJsonDocument::fromJson(json.toUtf8());
        QVERIFY(doc.isArray());
    }

    void hangWatchdogDetectsSyntheticStallAndPersistsJson() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        auto &wd = quesail::ui::UiHangWatchdog::instance();
        wd.clearCaptures();
        wd.setLightStallThresholdMs(120);
        wd.setSevereHangThresholdMs(300);
        wd.setEnableForTesting(true);
        wd.install(qApp, dir.path());

        {
            quesail::ui::UiActivityScope scope(QStringLiteral("synthetic_test_hang"));
            quesail::recordBreadcrumb(QStringLiteral("test"), QStringLiteral("hang_begin"), QStringLiteral("case=1"));
            QThread::msleep(450);
        }
        wd.recordHeartbeat();
        const auto captures = wd.recentCaptures(10);
        wd.shutdown();
        wd.setEnableForTesting(false);
        wd.setLightStallThresholdMs(250);
        wd.setSevereHangThresholdMs(1000);

        QVERIFY(!captures.isEmpty());
        bool foundSevere = false;
        for (const auto &c : captures) {
            if (c.severe && c.activity == QStringLiteral("synthetic_test_hang")) {
                foundSevere = true;
                break;
            }
        }
        QVERIFY(foundSevere);
        const auto persisted = quesail::ui::UiHangWatchdog::loadPersistedCaptures(dir.path(), 10);
        QVERIFY(!persisted.isEmpty());
    }

    void diagnosticBundlePackagesEverythingAndRedactsSecrets() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dataDir = dir.path();
        const QString logsDir = QDir(dataDir).filePath(QStringLiteral("logs"));
        QDir().mkpath(logsDir);

        quesail::clearRedactedSecrets();
        quesail::registerRedactedSecret(QStringLiteral("RegisteredLiteralPass!42"));
        {
            QFile f(QDir(logsDir).filePath(QStringLiteral("quesail.log")));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("2027-01-01T00:00:00.000Z [WARN] [sql] mysql://root:DsnSecret77@host/db "
                    "password=KvSecret88 Bearer BearerSecret99 api_key=sk-1234567890abcdef "
                    "RegisteredLiteralPass!42\n");
            f.write("-----BEGIN RSA PRIVATE KEY-----\nSUPERPRIVATEDATA\n-----END RSA PRIVATE KEY-----\n");
        }
        quesail::recordOperationTiming(quesail::TimedOperation::SwitchScriptRepo, 320, QStringLiteral("entries=90"));

        const QString zipPath = dir.filePath(QStringLiteral("bundle.zip"));
        quesail::DiagnosticBundleRequest req;
        req.dataDirectory = dataDir;
        req.outputZipPath = zipPath;
        req.appVersion = QStringLiteral("0.67.0-dev");
        req.uiSmoothnessReport = QStringLiteral("P95 18ms");
        req.startupReport = QStringLiteral("window_show=150ms");
        const auto res = quesail::exportDiagnosticBundle(req);
        QVERIFY2(res.ok, qPrintable(res.error));
        QVERIFY(res.includedEntries.contains(QStringLiteral("manifest.json")));
        QVERIFY(res.includedEntries.contains(QStringLiteral("ISSUE_SUMMARY.md")));
        QVERIFY(res.includedEntries.contains(QStringLiteral("logs/quesail.log")));
        QVERIFY(res.includedEntries.contains(QStringLiteral("perf/operation-timing.log")));

        const QFileInfo fi(zipPath);
        QVERIFY(fi.exists() && fi.size() > 100);

        // Verify ZIP integrity & zero secret leaks via Python zipfile module (cross-platform).
        QProcess py;
        py.start(QStringLiteral("python3"), QStringList{
            QStringLiteral("-c"),
            QStringLiteral(
                "import sys, zipfile\n"
                "with zipfile.ZipFile(sys.argv[1]) as zf:\n"
                "    assert zf.testzip() is None\n"
                "    joined = ''\n"
                "    for name in zf.namelist():\n"
                "        if not name.endswith('.dmp'):\n"
                "            joined += zf.read(name).decode('utf-8', 'replace')\n"
                "    for secret in ('DsnSecret77','KvSecret88','BearerSecret99','sk-1234567890abcdef','RegisteredLiteralPass!42','SUPERPRIVATEDATA'):\n"
                "        assert secret not in joined, f'LEAK: {secret}'\n"),
            zipPath,
        });
        QVERIFY(py.waitForFinished(10000));
        QCOMPARE(py.exitCode(), 0);
        quesail::clearRedactedSecrets();
    }

    void upgradedPerformanceCenterAndWidgetsRenderCleanly() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        MemoryMonitorDialog dialog(
            [&] {
                WorkspaceMemorySnapshot ws;
                ws.dataDirectory = dir.path();
                return ws;
            },
            [] { return QStringLiteral("ok"); },
            [] { return QStringLiteral("ok"); });
        quesail::ui::applyTheme(&dialog, quesail::ui::ThemeMode::Dark);
        dialog.setDataDirectory(dir.path());
        dialog.resize(980, 700);
        dialog.show();
        dialog.refreshOverview();

        auto *tabs = dialog.findChild<QTabWidget *>(QStringLiteral("memoryMonitorTabs"));
        QVERIFY(tabs);
        QVERIFY(tabs->count() >= 8);
        for (const auto *table : dialog.findChildren<QTableWidget *>()) {
            for (int r = 0; r < table->rowCount(); ++r) {
                for (int c = 0; c < table->columnCount(); ++c)
                    QVERIFY(table->cellWidget(r, c) == nullptr);
            }
        }

        quesail::ui::PerfStatusBadge badge;
        badge.setBadgeVisiblePreference(true);
        badge.refreshMetrics();
        QVERIFY(badge.text().contains(QStringLiteral("CPU")));
        QVERIFY(badge.text().contains(QStringLiteral("fps")));

        quesail::SessionSentinelInfo info;
        info.hadPreviousUncleanExit = true;
        info.exitKind = quesail::PreviousExitKind::NativeCrash;
        info.consecutiveQuickCrashes = 2;
        info.safeModeRecommended = true;
        quesail::ui::UncleanExitBanner banner(info, false);
        banner.show();
        QVERIFY(banner.isVisible());

        quesail::ui::applyTheme(&dialog, quesail::ui::ThemeMode::Light);
    }
};

QTEST_MAIN(ObservabilityDiagnosticsTest)
#include "observability_diagnostics_test.moc"
