// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/app_logger.hpp"
#include "quesail/cloud_auth.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/database_export_tools.hpp"
#include "quesail/database_types.hpp"
#include "quesail/dump_config.hpp"
#include "quesail/transport_test.hpp"
#include "quesail/types.hpp"
#include "quesail/vault_secret_client.hpp"

#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>

#include <atomic>
#include <mutex>

using namespace quesail;

namespace {

enum class FaultMode {
    Http401Json,
    Http500HtmlGarbage,
    ImmediateEof,
    RedisNoAuth,
};

class LoopbackFaultServer final {
public:
    explicit LoopbackFaultServer(FaultMode mode) : mode_(mode) {
        thread_ = new QThread;
        worker_ = new Worker(this);
        worker_->moveToThread(thread_);
        QObject::connect(thread_, &QThread::started, worker_, &Worker::start);
        QObject::connect(thread_, &QThread::finished, worker_, &QObject::deleteLater);
        thread_->start();
        while (!ready_.load())
            QThread::msleep(5);
    }

    ~LoopbackFaultServer() {
        if (thread_) {
            QMetaObject::invokeMethod(worker_, &Worker::stop, Qt::BlockingQueuedConnection);
            thread_->quit();
            thread_->wait();
            delete thread_;
        }
    }

    quint16 port() const { return port_.load(); }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1").arg(port_.load()); }

private:
    class Worker final : public QObject {
    public:
        explicit Worker(LoopbackFaultServer *owner) : owner_(owner) {}

        void start() {
            server_ = new QTcpServer(this);
            QObject::connect(server_, &QTcpServer::newConnection, this, [this] {
                while (QTcpSocket *sock = server_->nextPendingConnection()) {
                    QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
                    const FaultMode mode = owner_->mode_;
                    if (mode == FaultMode::ImmediateEof) {
                        sock->abort();
                        continue;
                    }
                    if (mode == FaultMode::RedisNoAuth) {
                        QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock] {
                            (void)sock->readAll();
                            sock->write("-NOAUTH Authentication required.\r\n");
                            sock->flush();
                            sock->disconnectFromHost();
                        });
                        continue;
                    }
                    QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, mode] {
                        (void)sock->readAll();
                        QByteArray body;
                        int status = 500;
                        if (mode == FaultMode::Http401Json) {
                            status = 401;
                            body = "{\"errors\":[\"permission denied\"]}";
                        } else {
                            status = 500;
                            body = "<html><body>Internal Error <<<garbage";
                        }
                        const QByteArray resp =
                            QStringLiteral("HTTP/1.1 %1 Error\r\nContent-Type: text/plain\r\n"
                                           "Content-Length: %2\r\nConnection: close\r\n\r\n")
                                .arg(status)
                                .arg(body.size())
                                .toLatin1() +
                            body;
                        sock->write(resp);
                        sock->flush();
                        sock->disconnectFromHost();
                    });
                }
            });
            server_->listen(QHostAddress::LocalHost, 0);
            owner_->port_.store(server_->serverPort());
            owner_->ready_.store(true);
        }

        void stop() {
            if (server_)
                server_->close();
        }

    private:
        LoopbackFaultServer *owner_ = nullptr;
        QTcpServer *server_ = nullptr;
    };

    FaultMode mode_;
    std::atomic<bool> ready_{false};
    std::atomic<quint16> port_{0};
    QThread *thread_ = nullptr;
    Worker *worker_ = nullptr;
};

} // namespace

class ProtocolFamilyContractTest final : public QObject {
    Q_OBJECT

private slots:
    void httpRestFamilyHandles401And500GarbageWithoutCrashOrSecretLeak() {
        const QString secretTok = QStringLiteral("SecretTok-998877");
        for (const FaultMode mode : {FaultMode::Http401Json, FaultMode::Http500HtmlGarbage, FaultMode::ImmediateEof}) {
            LoopbackFaultServer server(mode);

            SecretReference ref;
            ref.kind = SecretManagerKind::HashiCorpVault;
            ref.vaultTransport = VaultTransportMode::HttpApi;
            ref.vaultAddress = server.url();
            ref.vaultAuthSecret = secretTok;
            ref.referenceUri = QStringLiteral("vault://kv/data/app#password");

            SecretResolutionResult res = resolveVaultSecretHttp(ref, cancellation(), 2000, false);
            QVERIFY(!res.ok);
            QVERIFY(!res.error.isEmpty());
            QVERIFY2(!res.error.contains(secretTok), qPrintable(res.error));

            ConnectionProfile httpProf;
            httpProf.driver = DatabaseKind::MySQL;
            httpProf.http.enabled = true;
            httpProf.http.url = server.url() + QStringLiteral("/tunnel");
            httpProf.http.authentication = true;
            httpProf.http.user = QStringLiteral("ops");
            httpProf.http.password = secretTok;
            const TransportTestResult httpRes = testHttpTunnelTransport(httpProf, cancellation());
            QVERIFY(!httpRes.ok);
            QVERIFY2(!httpRes.error.contains(secretTok), qPrintable(httpRes.error));
        }
    }

    void tcpProtocolFamilyHandlesMalformedRespAndConnectionRefused() {
        LoopbackFaultServer redisFault(FaultMode::RedisNoAuth);
        ConnectionProfile redisProf;
        redisProf.driver = DatabaseKind::Redis;
        redisProf.host = QStringLiteral("127.0.0.1");
        redisProf.port = redisFault.port();
        redisProf.password = QStringLiteral("wrong-secret-42");
        redisProf.advanced.connectTimeout = 2;
        bool threw = false;
        QString errMsg;
        try {
            auto db = connectDatabase(redisProf);
            Q_UNUSED(db);
        } catch (const std::exception &e) {
            threw = true;
            errMsg = QString::fromUtf8(e.what());
        }
        QVERIFY(threw);
        QVERIFY(!errMsg.isEmpty());
        QVERIFY(!errMsg.contains(QStringLiteral("wrong-secret-42")));

        // Closed loopback port fails cleanly without hanging.
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        const quint16 deadPort = probe.serverPort();
        probe.close();

        ConnectionProfile memcachedProf;
        memcachedProf.driver = DatabaseKind::Memcached;
        memcachedProf.host = QStringLiteral("127.0.0.1");
        memcachedProf.port = deadPort;
        memcachedProf.advanced.connectTimeout = 1;
        bool memThrew = false;
        try {
            auto db = connectDatabase(memcachedProf);
            Q_UNUSED(db);
        } catch (const std::exception &) {
            memThrew = true;
        }
        QVERIFY(memThrew);
    }

    void allDatabaseKindsValidationDumpCapabilitiesAndExportDefensiveBoundary() {
        const auto kinds = allDatabaseKinds();
        QVERIFY(int(kinds.size()) >= 200);
        for (const DatabaseKind k : kinds) {
            const DumpCapabilities cap = dumpCapabilitiesFor(k);
            Q_UNUSED(cap);
            const bool cfgDump = supportsConfigurableDump(k);
            const bool schemaDump = supportsDatabaseSqlDump(k, false, false);
            const bool dataDump = supportsDatabaseSqlDump(k, false, true);
            Q_UNUSED(cfgDump);
            Q_UNUSED(schemaDump);
            Q_UNUSED(dataDump);

            // IoTDB must now be supported by configurable dump (regression guard).
            if (k == DatabaseKind::IoTDb)
                QVERIFY(supportsConfigurableDump(k));

            ConnectionProfile p;
            p.driver = k;
            p.host = QStringLiteral("127.0.0.1");
            p.credentialSource = CredentialSource::Passwordless;
            QVERIFY(!connectionCharset(p).isEmpty());
            const ConnectionProfile resolved = resolveCredentials(p);
            QVERIFY(resolved.password.isEmpty());
        }
    }

    void crashReportRedactsDatabaseAndVaultSecrets() {
        const QString dbPwd = QStringLiteral("DbS3cr3t!7788");
        const QString vaultTok = QStringLiteral("hvs.CAESIJFakeVaultTokenForTesting123456");
        const QString headerTok = QStringLiteral("custom-vault-hdr-9988");
        registerRedactedSecret(dbPwd);
        const QString raw = QStringLiteral(
            "failed connecting postgresql://app:%1@prod:5432/db "
            "X-Vault-Token: %2 vaultAuthSecret=%3 "
            "Authorization: Bearer jwt_sample_token_1234567890")
                                .arg(dbPwd, headerTok, vaultTok);
        const QString report = formatCrashExceptionReport(
            QStringLiteral("0.66.0"),
            QStringLiteral("contract-test"),
            QStringLiteral("std::runtime_error"),
            raw,
            QStringLiteral("worker-1"));
        clearRedactedSecrets();

        QVERIFY2(!report.contains(dbPwd), qPrintable(report));
        QVERIFY2(!report.contains(headerTok), qPrintable(report));
        QVERIFY2(!report.contains(vaultTok), qPrintable(report));
        QVERIFY2(!report.contains(QStringLiteral("jwt_sample_token_1234567890")), qPrintable(report));
    }
};

QTEST_MAIN(ProtocolFamilyContractTest)
#include "protocol_family_contract_test.moc"
