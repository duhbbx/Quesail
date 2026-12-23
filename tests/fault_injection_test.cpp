#include "quesail/app_logger.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/catalog_session_helpers.hpp"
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

    void catalogSessionProfileSharesMySqlAcrossDatabases() {
        using namespace quesail;
        CatalogNode node;
        node.kind = QStringLiteral("tables");
        node.database = QStringLiteral("other_db");

        for (DatabaseKind kind : {DatabaseKind::MySQL, DatabaseKind::MariaDB,
                                  DatabaseKind::TiDB, DatabaseKind::OceanBase}) {
            ConnectionProfile p;
            p.driver = kind;
            p.database = QStringLiteral("initial_db");
            const auto resolved = resolveCatalogSessionProfile(p, node);
            QCOMPARE(resolved.database, QStringLiteral("initial_db"));
        }

        for (DatabaseKind kind : {DatabaseKind::Dolt, DatabaseKind::PolarDbX,
                                  DatabaseKind::PostgreSQL, DatabaseKind::SQLServer}) {
            ConnectionProfile p;
            p.driver = kind;
            p.database = QStringLiteral("initial_db");
            const auto resolved = resolveCatalogSessionProfile(p, node);
            QCOMPARE(resolved.database, QStringLiteral("other_db"));
        }

        for (DatabaseKind kind : {DatabaseKind::Oracle, DatabaseKind::Dameng}) {
            ConnectionProfile p;
            p.driver = kind;
            p.database = QStringLiteral("service_db");
            const auto resolved = resolveCatalogSessionProfile(p, node);
            QCOMPARE(resolved.database, QStringLiteral("service_db"));
        }
    }

    void catalogDisconnectRetryReconnectsOnceOnStaleSession() {
        using namespace quesail;
        const auto token = cancellation();

        // 1. Reused session throwing transient disconnect -> reset once, retry once, succeed
        {
            int attempts = 0, resets = 0;
            const auto res = executeCatalogWithDisconnectRetry(
                true, token,
                [&]() -> std::pair<CatalogResult, bool> {
                    ++attempts;
                    if (attempts == 1)
                        throw std::runtime_error("Lost connection to MySQL server during query");
                    CatalogResult ok;
                    CatalogNode item;
                    item.name = QStringLiteral("orders");
                    ok.nodes.push_back(item);
                    return {ok, true};
                },
                [&] { ++resets; });
            QCOMPARE(attempts, 2);
            QCOMPARE(resets, 1);
            QVERIFY(res.error.isEmpty());
            QCOMPARE(res.nodes.size(), 1);
        }

        // 2. Reused session returning error + unhealthy -> reset once, retry once, succeed
        {
            int attempts = 0, resets = 0;
            const auto res = executeCatalogWithDisconnectRetry(
                true, token,
                [&]() -> std::pair<CatalogResult, bool> {
                    ++attempts;
                    CatalogResult out;
                    if (attempts == 1) {
                        out.error = QStringLiteral("MySQL server has gone away");
                        return {out, false};
                    }
                    return {out, true};
                },
                [&] { ++resets; });
            QCOMPARE(attempts, 2);
            QCOMPARE(resets, 1);
            QVERIFY(res.error.isEmpty());
        }

        // 3. Reused session throwing hard error -> no retry, propagate error
        {
            int attempts = 0, resets = 0;
            bool threw = false;
            try {
                (void)executeCatalogWithDisconnectRetry(
                    true, token,
                    [&]() -> std::pair<CatalogResult, bool> {
                        ++attempts;
                        throw std::runtime_error("Access denied for user");
                    },
                    [&] { ++resets; });
            } catch (const std::exception &) {
                threw = true;
            }
            QVERIFY(threw);
            QCOMPARE(attempts, 1);
            QCOMPARE(resets, 0);
        }

        // 4. Fresh session throwing transient disconnect -> no retry
        {
            int attempts = 0, resets = 0;
            bool threw = false;
            try {
                (void)executeCatalogWithDisconnectRetry(
                    false, token,
                    [&]() -> std::pair<CatalogResult, bool> {
                        ++attempts;
                        throw std::runtime_error("Lost connection to MySQL server during query");
                    },
                    [&] { ++resets; });
            } catch (const std::exception &) {
                threw = true;
            }
            QVERIFY(threw);
            QCOMPARE(attempts, 1);
            QCOMPARE(resets, 0);
        }

        // 5. Cancelled token -> no retry
        {
            auto cancelledToken = cancellation();
            cancelledToken->store(true);
            int attempts = 0, resets = 0;
            bool threw = false;
            try {
                (void)executeCatalogWithDisconnectRetry(
                    true, cancelledToken,
                    [&]() -> std::pair<CatalogResult, bool> {
                        ++attempts;
                        throw std::runtime_error("Lost connection to MySQL server during query");
                    },
                    [&] { ++resets; });
            } catch (const std::exception &) {
                threw = true;
            }
            QVERIFY(threw);
            QCOMPARE(attempts, 1);
            QCOMPARE(resets, 0);
        }
    }

    void defaultConnectionOptionsEnableKeepAliveAndRelaxConnectTimeout() {
        using namespace quesail;
        const AdvancedConnectionOptions defaults;
        QCOMPARE(defaults.connectTimeout, 10);
        QVERIFY(defaults.keepAlive);
        QCOMPARE(defaults.keepAliveSeconds, 60);

        ConnectionProfile emptyParsed;
        emptyParsed.driver = DatabaseKind::MySQL;
        readConnectionOptions(emptyParsed, QJsonObject{});
        QCOMPARE(emptyParsed.advanced.connectTimeout, 10);
        QVERIFY(emptyParsed.advanced.keepAlive);
        QCOMPARE(emptyParsed.advanced.keepAliveSeconds, 60);

        ConnectionProfile disabledKeepAlive;
        disabledKeepAlive.driver = DatabaseKind::MySQL;
        readConnectionOptions(disabledKeepAlive,
                              QJsonObject{{QStringLiteral("advanced"),
                                           QJsonObject{{QStringLiteral("keepAlive"), false},
                                                       {QStringLiteral("connectTimeout"), 15},
                                                       {QStringLiteral("keepAliveSeconds"), 120}}}});
        QCOMPARE(disabledKeepAlive.advanced.connectTimeout, 15);
        QVERIFY(!disabledKeepAlive.advanced.keepAlive);
        QCOMPARE(disabledKeepAlive.advanced.keepAliveSeconds, 120);
    }
};

QTEST_MAIN(FaultInjectionTest)
#include "fault_injection_test.moc"
