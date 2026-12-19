#include "quesail/app_logger.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QElapsedTimer>
#include <QProcess>
#include <QtTest>
#include <thread>

class FaultInjectionTest final : public QObject {
    Q_OBJECT

private slots:
    void crashReportRedactsSecretsCompletely() {
        const QString secret = QStringLiteral("UltraS3cr3t!Pass#99");
        quesail::registerRedactedSecret(secret);
        const QString raw = QStringLiteral(
            "connect failed for postgresql://admin:%1@db.internal:5432/prod "
            "password=%1 Authorization: Bearer tok_live_abc123456789")
                                .arg(secret);
        const QString report = quesail::formatCrashExceptionReport(
            QStringLiteral("0.62.0"),
            QStringLiteral("fault-test"),
            QStringLiteral("std::runtime_error"),
            raw,
            QStringLiteral("worker-1"));
        QVERIFY(!report.contains(secret));
        QVERIFY(!report.contains(QStringLiteral("tok_live_abc123456789")));
        quesail::clearRedactedSecrets();
    }

    void cancellationSignalsPromptlyAcrossThreads() {
        auto token = quesail::cancellation();
        std::atomic<bool> observed{false};
        std::thread worker([token, &observed] {
            while (!token->load(std::memory_order_acquire))
                std::this_thread::yield();
            observed.store(true, std::memory_order_release);
        });
        QElapsedTimer timer;
        timer.start();
        token->store(true, std::memory_order_release);
        worker.join();
        QVERIFY(observed.load(std::memory_order_acquire));
        QVERIFY(timer.elapsed() < 2000);
    }

    void killedSubprocessFailsCleanlyWithoutHang() {
        QProcess child;
#ifdef Q_OS_WIN
        child.start(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("ping -n 30 127.0.0.1 >nul")});
#else
        child.start(QStringLiteral("/bin/sleep"), {QStringLiteral("30")});
#endif
        QVERIFY(child.waitForStarted(3000));
        QElapsedTimer timer;
        timer.start();
        child.kill();
        QVERIFY(child.waitForFinished(3000));
        QVERIFY(timer.elapsed() < 3000);
        QVERIFY(child.exitStatus() == QProcess::CrashExit || child.exitCode() != 0);
    }

    void queryLimitsEnforceBoundedDefaults() {
        quesail::QueryLimits limits;
        QVERIFY(limits.maxRows > 0 && limits.maxRows <= 10000);
        QVERIFY(limits.maxBytes > 0 && limits.maxBytes <= 64 * 1024 * 1024);
        QVERIFY(limits.maxCellBytes > 0 && limits.maxCellBytes <= 1024 * 1024);
    }
};

QTEST_MAIN(FaultInjectionTest)
#include "fault_injection_test.moc"
