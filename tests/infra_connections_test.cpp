#include <QApplication>
#include <QDir>
#include <QFile>
#include <QMenu>
#include <QMutex>
#include <QMutexLocker>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QWaitCondition>

#include "connection_dialog.hpp"
#include "main_window.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database_types.hpp"
#include "quesail/infra_connection.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_service.hpp"
#include "quesail/server_tools.hpp"
#include "quesail/ssh_session.hpp"
#include <atomic>
#include <stdexcept>

using namespace quesail;

namespace {

class LoopbackServerThread final : public QThread {
public:
    enum Mode { S3BucketsXml, TelnetBanner, TcpAcceptOnly };
    explicit LoopbackServerThread(Mode mode) : mode_(mode) {}
    ~LoopbackServerThread() override {
        stop();
    }

    bool startAndWaitPort(quint16 &portOut) {
        start();
        QMutexLocker lock(&mutex_);
        while (!ready_ && !failed_) {
            cond_.wait(&mutex_, 3000);
        }
        portOut = port_;
        return ready_;
    }

    void stop() {
        requestInterruption();
        quit();
        wait(2000);
    }

    QString lastRequestHead() {
        QMutexLocker lock(&mutex_);
        return lastRequestHead_;
    }

protected:
    void run() override {
        QTcpServer server;
        if (!server.listen(QHostAddress::LocalHost, 0)) {
            QMutexLocker lock(&mutex_);
            failed_ = true;
            cond_.wakeAll();
            return;
        }
        {
            QMutexLocker lock(&mutex_);
            port_ = server.serverPort();
            ready_ = true;
            cond_.wakeAll();
        }
        QTimer timer;
        timer.setInterval(20);
        connect(&timer, &QTimer::timeout, &timer, [&] {
            if (isInterruptionRequested()) {
                server.close();
                exit(0);
            }
        });
        timer.start();

        connect(&server, &QTcpServer::newConnection, &server, [&] {
            while (server.hasPendingConnections()) {
                auto *sock = server.nextPendingConnection();
                if (mode_ == TelnetBanner) {
                    // IAC WILL ECHO + plain banner
                    sock->write(QByteArray("\xff\xfb\x01Welcome-Telnet-Mock\r\n", 24));
                    sock->flush();
                } else if (mode_ == S3BucketsXml) {
                    connect(sock, &QTcpSocket::readyRead, sock, [this, sock] {
                        const QByteArray req = sock->readAll();
                        {
                            QMutexLocker lock(&mutex_);
                            lastRequestHead_ = QString::fromUtf8(req.left(256));
                        }
                        const QByteArray xml =
                            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                            "<ListAllMyBucketsResult><Buckets>"
                            "<Bucket><Name>logs-prod</Name><CreationDate>2026-01-01T00:00:00Z</CreationDate></Bucket>"
                            "<Bucket><Name>backups-db</Name><CreationDate>2026-02-02T00:00:00Z</CreationDate></Bucket>"
                            "</Buckets></ListAllMyBucketsResult>";
                        const QByteArray http =
                            "HTTP/1.1 200 OK\r\n"
                            "Server: MockS3/1.0\r\n"
                            "Content-Type: application/xml\r\n"
                            "Connection: close\r\n"
                            "Content-Length: " + QByteArray::number(xml.size()) + "\r\n\r\n" + xml;
                        sock->write(http);
                        sock->flush();
                        sock->disconnectFromHost();
                    });
                } else if (mode_ == TcpAcceptOnly) {
                    sock->disconnectFromHost();
                }
            }
        });

        exec();
    }

private:
    Mode mode_;
    QMutex mutex_;
    QWaitCondition cond_;
    quint16 port_ = 0;
    bool ready_ = false;
    bool failed_ = false;
    QString lastRequestHead_;
};

} // namespace

class InfraConnectionsTest final : public QObject {
    Q_OBJECT

private slots:
    void profileRoundTripAndNoPlaintextSecrets() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("profiles.db"));

        ConnectionProfile oss;
        oss.id = QStringLiteral("p-oss");
        oss.name = QStringLiteral("Aliyun Prod");
        oss.driver = DatabaseKind::AliyunOss;
        oss.host = QStringLiteral("oss-cn-hangzhou.aliyuncs.com");
        oss.port = 443;
        oss.tls = true;
        oss.user = QStringLiteral("ak-oss-public");
        oss.password = QStringLiteral("secret-test-oss-key");
        oss.objectStorage.region = QStringLiteral("cn-hangzhou");
        oss.objectStorage.bucket = QStringLiteral("app-assets");
        oss.objectStorage.pathStyle = false;

        ConnectionProfile cos = oss;
        cos.id = QStringLiteral("p-cos");
        cos.name = QStringLiteral("Tencent COS");
        cos.driver = DatabaseKind::TencentCos;
        cos.host = QStringLiteral("cos.ap-guangzhou.myqcloud.com");
        cos.password = QStringLiteral("secret-test-cos-key");

        ConnectionProfile serial;
        serial.id = QStringLiteral("p-serial");
        serial.name = QStringLiteral("Console Serial");
        serial.driver = DatabaseKind::SerialPort;
        serial.host = QStringLiteral("/dev/cu.usbserial-101");
        serial.port = 1;
        serial.comm.baudRate = 115200;
        serial.comm.dataBits = 8;
        serial.comm.stopBits = 1;
        serial.comm.parity = QStringLiteral("N");
        serial.comm.lineEnding = 2;
        serial.comm.hexDisplay = true;

        ConnectionProfile k8s;
        k8s.id = QStringLiteral("p-k8s");
        k8s.name = QStringLiteral("Prod K8s");
        k8s.driver = DatabaseKind::Kubernetes;
        k8s.host = QStringLiteral("https://10.0.0.10:6443");
        k8s.port = 6443;
        k8s.password = QStringLiteral("secret-test-k8s-token");
        k8s.kubernetes.kubeconfigPath = QStringLiteral("~/.kube/config");
        k8s.kubernetes.context = QStringLiteral("prod-cluster");
        k8s.kubernetes.defaultNamespace = QStringLiteral("payments");
        k8s.kubernetes.insecureSkipTlsVerify = true;

        ConnectionProfile ldap;
        ldap.id = QStringLiteral("p-ldap");
        ldap.name = QStringLiteral("Corp LDAP");
        ldap.driver = DatabaseKind::Ldap;
        ldap.host = QStringLiteral("ldap.internal");
        ldap.port = 389;
        ldap.tls = false;
        ldap.user = QStringLiteral("cn=admin,dc=example,dc=com");
        ldap.password = QStringLiteral("secret-test-ldap-pass");
        ldap.ldap.startTls = true;
        ldap.ldap.baseDn = QStringLiteral("dc=example,dc=com");
        ldap.ldap.defaultFilter = QStringLiteral("(objectClass=person)");
        ldap.ldap.maskSecrets = true;

        ConnectionProfile ssh;
        ssh.id = QStringLiteral("p-ssh");
        ssh.name = QStringLiteral("App Bastion");
        ssh.driver = DatabaseKind::Ssh;
        ssh.host = QStringLiteral("10.1.2.3");
        ssh.port = 22;
        ssh.ssh.enabled = true;
        ssh.ssh.host = QStringLiteral("10.1.2.3");
        ssh.ssh.port = 22;
        ssh.ssh.user = QStringLiteral("ops");
        ssh.ssh.authentication = SshAuthentication::Password;
        ssh.ssh.password = QStringLiteral("secret-test-ssh-pwd");
        ssh.ssh.x11Forwarding = true;
        ssh.ssh.x11Screen = 2;
        ssh.ssh.x11Display = QStringLiteral("127.0.0.1:0");
        ssh.ssh.x11SingleConnection = true;
        ssh.ssh.portForwards = {
            {QStringLiteral("f1"), QStringLiteral("pg"), SshForwardMode::Local, QStringLiteral("127.0.0.1"), 15432, QStringLiteral("db.internal"), 5432, true},
            {QStringLiteral("f2"), QStringLiteral("hook"), SshForwardMode::Remote, QStringLiteral("0.0.0.0"), 18080, QStringLiteral("127.0.0.1"), 8080, false},
            {QStringLiteral("f3"), QStringLiteral("socks"), SshForwardMode::Dynamic, QStringLiteral("127.0.0.1"), 11080, QString{}, 0, true}
        };

        ProfileStore store(dbPath);
        store.saveWorkspace({{oss, cos, serial, k8s, ldap, ssh}, {}});

        const QByteArray rawDb = [&] {
            QFile f(dbPath);
            if (!f.open(QIODevice::ReadOnly)) return QByteArray{};
            return f.readAll();
        }();
        QVERIFY(!rawDb.contains("secret-test-oss-key"));
        QVERIFY(!rawDb.contains("secret-test-cos-key"));
        QVERIFY(!rawDb.contains("secret-test-k8s-token"));
        QVERIFY(!rawDb.contains("secret-test-ldap-pass"));
        QVERIFY(!rawDb.contains("secret-test-ssh-pwd"));

        const auto loaded = store.loadWorkspace();
        QCOMPARE(loaded.connections.size(), 6);
        QCOMPARE(loaded.connections[0].objectStorage.bucket, QStringLiteral("app-assets"));
        QCOMPARE(loaded.connections[1].driver, DatabaseKind::TencentCos);
        QCOMPARE(loaded.connections[2].comm.baudRate, 115200);
        QVERIFY(loaded.connections[2].comm.hexDisplay);
        QCOMPARE(loaded.connections[3].kubernetes.context, QStringLiteral("prod-cluster"));
        QVERIFY(loaded.connections[3].kubernetes.insecureSkipTlsVerify);
        QVERIFY(loaded.connections[4].ldap.startTls);
        QCOMPARE(loaded.connections[4].ldap.baseDn, QStringLiteral("dc=example,dc=com"));
        QVERIFY(loaded.connections[5].ssh.x11Forwarding);
        QCOMPARE(loaded.connections[5].ssh.x11Screen, 2);
        QCOMPARE(loaded.connections[5].ssh.portForwards.size(), 3);
        QCOMPARE(loaded.connections[5].ssh.portForwards[2].mode, SshForwardMode::Dynamic);
        QCOMPARE(loaded.connections[5].ssh.portForwards[2].bindPort, 11080);
    }

    void validationAndSshForwardRules() {
        ConnectionProfile p;
        p.driver = DatabaseKind::AmazonS3;
        p.host = QStringLiteral("s3.amazonaws.com");
        p.port = 443;
        p.user = QStringLiteral("AKIA123");
        p.objectStorage.region = QStringLiteral("us-east-1");
        validateConnectionOptions(p);

        p.host.clear();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, validateConnectionOptions(p));

        ConnectionProfile ssh;
        ssh.driver = DatabaseKind::Ssh;
        ssh.ssh.enabled = true;
        ssh.ssh.host = QStringLiteral("10.0.0.1");
        ssh.ssh.port = 22;
        ssh.ssh.user = QStringLiteral("root");
        ssh.ssh.x11Forwarding = true;
        ssh.ssh.x11Screen = -1;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, validateConnectionOptions(ssh));

        ssh.ssh.x11Screen = 0;
        ssh.ssh.portForwards.append(
            {QStringLiteral("r1"), QStringLiteral("pg"), SshForwardMode::Local, QStringLiteral("127.0.0.1"), 0, QStringLiteral("127.0.0.1"), 5432, true});
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, validateConnectionOptions(ssh));

        ssh.ssh.portForwards[0].bindPort = 15432;
        ssh.ssh.portForwards.append(
            {QStringLiteral("r2"), QStringLiteral("socks"), SshForwardMode::Dynamic, QStringLiteral("127.0.0.1"), 1080, QString{}, 0, true});
        validateConnectionOptions(ssh);
    }

    void loopbackInfraConnectionTestsAndCatalogs() {
        // 1. S3 / OSS / COS / Kodo loopback test & bucket discovery
        LoopbackServerThread s3Server(LoopbackServerThread::S3BucketsXml);
        quint16 s3Port = 0;
        QVERIFY(s3Server.startAndWaitPort(s3Port));

        for (auto kind : {DatabaseKind::AliyunOss, DatabaseKind::TencentCos,
                          DatabaseKind::AmazonS3, DatabaseKind::QiniuKodo}) {
            ConnectionProfile s3;
            s3.id = QStringLiteral("s3-id");
            s3.name = databaseKindName(kind);
            s3.driver = kind;
            s3.host = QStringLiteral("127.0.0.1");
            s3.port = s3Port;
            s3.tls = false;
            s3.user = QStringLiteral("test-ak");
            s3.password = QStringLiteral("test-sk");
            s3.objectStorage.region = QStringLiteral("us-east-1");
            s3.objectStorage.pathStyle = true;

            const auto outcome = testInfraConnection(s3);
            QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
            QVERIFY(outcome.serverVersion.contains(QStringLiteral("200")));
            QVERIFY(s3Server.lastRequestHead().contains("AWS4-HMAC-SHA256"));

            CatalogNode root;
            root.kind = QStringLiteral("connection");
            const auto cat = loadInfraCatalog(s3, root);
            QVERIFY2(cat.error.isEmpty(), qPrintable(cat.error));
            QCOMPARE(cat.nodes.size(), 2);
            QCOMPARE(cat.nodes[0].kind, QStringLiteral("storage_bucket"));
            QCOMPARE(cat.nodes[0].name, QStringLiteral("logs-prod"));
            QCOMPARE(cat.nodes[1].name, QStringLiteral("backups-db"));
        }
        s3Server.stop();

        // 2. Telnet loopback banner test
        LoopbackServerThread telnetServer(LoopbackServerThread::TelnetBanner);
        quint16 telnetPort = 0;
        QVERIFY(telnetServer.startAndWaitPort(telnetPort));

        ConnectionProfile telnet;
        telnet.driver = DatabaseKind::Telnet;
        telnet.host = QStringLiteral("127.0.0.1");
        telnet.port = telnetPort;
        const auto telnetRes = testInfraConnection(telnet);
        QVERIFY2(telnetRes.result.error.isEmpty(), qPrintable(telnetRes.result.error));
        QVERIFY(telnetRes.serverVersion.contains(QStringLiteral("Welcome-Telnet-Mock")));
        telnetServer.stop();

        // 3. TCP Socket client + server bind test
        LoopbackServerThread tcpServer(LoopbackServerThread::TcpAcceptOnly);
        quint16 tcpPort = 0;
        QVERIFY(tcpServer.startAndWaitPort(tcpPort));

        ConnectionProfile tcpClient;
        tcpClient.driver = DatabaseKind::TcpSocket;
        tcpClient.comm.mode = QStringLiteral("client");
        tcpClient.host = QStringLiteral("127.0.0.1");
        tcpClient.port = tcpPort;
        const auto tcpClientRes = testInfraConnection(tcpClient);
        QVERIFY2(tcpClientRes.result.error.isEmpty(), qPrintable(tcpClientRes.result.error));
        tcpServer.stop();

        ConnectionProfile tcpBind;
        tcpBind.driver = DatabaseKind::TcpSocket;
        tcpBind.comm.mode = QStringLiteral("server");
        tcpBind.host = QStringLiteral("127.0.0.1");
        tcpBind.port = 59499;
        // Just verify validateConnectionOptions passes for TcpSocket server mode
        validateConnectionOptions(tcpBind);

        // 4. SSH 8-child node catalog test
        ConnectionProfile ssh;
        ssh.id = QStringLiteral("ssh-id");
        ssh.driver = DatabaseKind::Ssh;
        ssh.ssh.enabled = true;
        ssh.ssh.host = QStringLiteral("127.0.0.1");
        ssh.ssh.port = 22;
        ssh.ssh.user = QStringLiteral("ops");
        ssh.ssh.portForwards.append(
            {QStringLiteral("r1"), QStringLiteral("pg"), SshForwardMode::Local, QStringLiteral("127.0.0.1"), 15432, QStringLiteral("127.0.0.1"), 5432, true});
        CatalogNode sshRoot;
        sshRoot.kind = QStringLiteral("connection");
        const auto sshCat = loadInfraCatalog(ssh, sshRoot);
        QCOMPARE(sshCat.nodes.size(), 13);
        QCOMPARE(sshCat.nodes[0].kind, QStringLiteral("ssh_terminal"));
        QCOMPARE(sshCat.nodes[1].kind, QStringLiteral("ssh_sftp"));
        QCOMPARE(sshCat.nodes[2].kind, QStringLiteral("ssh_forwards"));
        QCOMPARE(sshCat.nodes[3].kind, QStringLiteral("ssh_processes"));
        QCOMPARE(sshCat.nodes[4].kind, QStringLiteral("ssh_systemd"));
        QCOMPARE(sshCat.nodes[5].kind, QStringLiteral("ssh_nginx"));
        QCOMPARE(sshCat.nodes[6].kind, QStringLiteral("ssh_docker"));
        QCOMPARE(sshCat.nodes[7].kind, QStringLiteral("ssh_frp"));
        QCOMPARE(sshCat.nodes[8].kind, QStringLiteral("ssh_dns"));
        QCOMPARE(sshCat.nodes[9].kind, QStringLiteral("ssh_firewall"));
        QCOMPARE(sshCat.nodes[10].kind, QStringLiteral("ssh_python"));
        QCOMPARE(sshCat.nodes[11].kind, QStringLiteral("ssh_updates"));
        QCOMPARE(sshCat.nodes[12].kind, QStringLiteral("ssh_file_search"));
    }

    void nodeActionsSeparationCheck() {
        const QList<NodeAction> connMgmt{
            NodeAction::Connect, NodeAction::Disconnect, NodeAction::ViewConnection,
            NodeAction::EditConnection, NodeAction::DeleteConnection, NodeAction::DuplicateConnection,
            NodeAction::RenameConnection, NodeAction::ExportConnection, NodeAction::MoveConnection
        };

        for (const QString &childKind : {QStringLiteral("ssh_terminal"), QStringLiteral("ssh_sftp"),
                                         QStringLiteral("ssh_forwards"), QStringLiteral("ssh_processes"),
                                         QStringLiteral("ssh_systemd"), QStringLiteral("ssh_nginx"),
                                         QStringLiteral("ssh_docker"), QStringLiteral("ssh_frp"),
                                         QStringLiteral("ssh_dns"), QStringLiteral("ssh_firewall"),
                                         QStringLiteral("ssh_python"), QStringLiteral("ssh_updates"),
                                         QStringLiteral("ssh_file_search"),
                                         QStringLiteral("storage_bucket"), QStringLiteral("k8s_namespace"),
                                         QStringLiteral("k8s_resource_kind"), QStringLiteral("ldap_entry")}) {
            CatalogNode node;
            node.kind = childKind;
            const auto actions = nodeActions(node, true, DatabaseKind::Ssh);
            QVERIFY(actions.contains(NodeAction::Preview));
            for (const auto mgmt : connMgmt) {
                QVERIFY2(!actions.contains(mgmt), qPrintable(QStringLiteral("Connection action leaked onto child ") + childKind));
            }
        }

        CatalogNode connNode;
        connNode.kind = QStringLiteral("connection");
        const auto ossActions = nodeActions(connNode, false, DatabaseKind::AliyunOss);
        QVERIFY(ossActions.contains(NodeAction::Connect));
        QVERIFY(ossActions.contains(NodeAction::Refresh));
        QVERIFY(!ossActions.contains(NodeAction::NewQuery));
        QVERIFY(!ossActions.contains(NodeAction::NewDatabase));
        QVERIFY(!ossActions.contains(NodeAction::SearchDatabase));

        const auto commActions = nodeActions(connNode, false, DatabaseKind::SerialPort);
        QVERIFY(commActions.contains(NodeAction::Connect));
        QVERIFY(!commActions.contains(NodeAction::Refresh));
        QVERIFY(!commActions.contains(NodeAction::NewQuery));
    }

    void dialogUiAndToolsMenuCleanupCheck() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryService service;

        {
            ConnectionProfile seed;
            seed.driver = DatabaseKind::TencentCos;
            ConnectionDialog dlg(seed, false, {}, service);
            auto *name = dlg.findChild<QLineEdit *>(QStringLiteral("connectionName"));
            auto *host = dlg.findChild<QLineEdit *>(QStringLiteral("connectionHost"));
            auto *user = dlg.findChild<QLineEdit *>(QStringLiteral("connectionUser"));
            auto *pwd = dlg.findChild<QLineEdit *>(QStringLiteral("connectionPassword"));
            auto *region = dlg.findChild<QLineEdit *>(QStringLiteral("storageRegion"));
            auto *bucket = dlg.findChild<QLineEdit *>(QStringLiteral("storageBucket"));
            QVERIFY(name && host && user && pwd && region && bucket);
            name->setText(QStringLiteral("COS UI"));
            host->setText(QStringLiteral("cos.ap-shanghai.myqcloud.com"));
            user->setText(QStringLiteral("AK123"));
            pwd->setText(QStringLiteral("SK456"));
            region->setText(QStringLiteral("ap-shanghai"));
            bucket->setText(QStringLiteral("my-bucket"));
            const auto out = dlg.profile();
            QCOMPARE(out.driver, DatabaseKind::TencentCos);
            QCOMPARE(out.objectStorage.region, QStringLiteral("ap-shanghai"));
            QCOMPARE(out.objectStorage.bucket, QStringLiteral("my-bucket"));
        }

        {
            ConnectionProfile k8sSeed;
            k8sSeed.driver = DatabaseKind::Kubernetes;
            ConnectionDialog dlg(k8sSeed, false, {}, service);
            auto *ns = dlg.findChild<QLineEdit *>(QStringLiteral("kubeDefaultNamespace"));
            auto *skipTls = dlg.findChild<QCheckBox *>(QStringLiteral("kubeSkipTls"));
            QVERIFY(ns && skipTls);
            ns->setText(QStringLiteral("staging"));
            skipTls->setChecked(true);
            const auto out = dlg.profile();
            QCOMPARE(out.driver, DatabaseKind::Kubernetes);
            QCOMPARE(out.kubernetes.defaultNamespace, QStringLiteral("staging"));
            QVERIFY(out.kubernetes.insecureSkipTlsVerify);
        }

        MainWindow window(dir.path(), nullptr, nullptr, false, false);
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("menuObjectStorage")));
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("menuServerOps")));
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("menuCommTools")));
        QVERIFY(!window.findChild<QAction *>(QStringLiteral("menuInfraBrowser")));
    }

    void sshSessionPoolReuseReconnectCancellationAndEviction() {
        struct MockState {
            std::atomic_int created{0};
            std::atomic_int destroyed{0};
            std::atomic_int keepAlives{0};
            std::atomic_bool failKeepAliveOnFirst{false};
            std::atomic_bool throwExecOnceOnReused{false};
        };

        class MockSshSession final : public SshSession {
        public:
            MockSshSession(int id, std::shared_ptr<MockState> st) : id_(id), state_(std::move(st)) {}
            ~MockSshSession() override { ++state_->destroyed; }

            QString serverBanner() const override { return QStringLiteral("SSH-2.0-Mock"); }
            void openShell(int, int, const QString &) override {}
            void keepAlive() override {
                ++state_->keepAlives;
                if (state_->failKeepAliveOnFirst.exchange(false))
                    throw std::runtime_error("keepalive lost");
            }
            void resizeShell(int, int) override {}
            void sendShell(QByteArray) override {}
            SshShellOutput pollShell() override { return {}; }
            SftpDirectory list(const QString &path) override { return {path, {}, false}; }
            void mkdir(const QString &) override {}
            void rename(const QString &, const QString &) override {}
            void remove(const QString &, bool) override {}
            void download(const QString &, const QString &, const Cancellation &, const SftpProgress &, bool) override {}
            void upload(const QString &, const QString &, const Cancellation &, const SftpProgress &) override {}
            void setPermissions(const QString &, int, int) override {}
            SftpFileSnapshot readFile(const QString &remote) override {
                if (id_ == 1 && state_->throwExecOnceOnReused.exchange(false))
                    throw std::runtime_error("stale socket");
                return {remote.toUtf8(), 100, 0644};
            }
            std::optional<SftpFileSnapshot> saveFile(const QString &, const QByteArray &,
                                                     const std::optional<SftpFileSnapshot> &,
                                                     SftpFileSnapshot *) override {
                return std::nullopt;
            }
            bool authorizePublicKey(const QByteArray &) override { return true; }
            void transferFile(bool, const QString &, const QString &, bool, const QString &, bool,
                              const Cancellation &, const SftpProgress &) override {}
            SshExecResult execCommand(const QString &command, const Cancellation &cancel, qint64) override {
                if (cancel && cancel->load())
                    return {QString{}, QString{}, -1, false, true};
                if (state_->throwExecOnceOnReused.exchange(false))
                    throw std::runtime_error("broken pipe");
                if (command == QStringLiteral("cancel_mid_run"))
                    return {QStringLiteral("partial"), {}, -1, false, true};
                return {QStringLiteral("sess=%1:%2").arg(id_).arg(command), {}, 0, false, false};
            }

        private:
            int id_;
            std::shared_ptr<MockState> state_;
        };

        auto state = std::make_shared<MockState>();
        SshSessionPoolOptions opts;
        opts.maxIdlePerHost = 1;
        opts.maxTotalIdle = 4;
        opts.idleTimeoutMs = 60000;
        opts.keepAliveIntervalMs = 0; // Always run keepAlive probe on acquire.
        opts.factory = [state](const ConnectionProfile &, const Cancellation &cancel) -> std::unique_ptr<SshSession> {
            if (cancel && cancel->load())
                throw std::runtime_error("cancelled");
            const int id = ++state->created;
            return std::make_unique<MockSshSession>(id, state);
        };

        SshSessionPool pool(opts);
        ConnectionProfile p;
        p.id = QStringLiteral("ssh-pool-1");
        p.driver = DatabaseKind::Ssh;
        p.ssh.enabled = true;
        p.ssh.host = QStringLiteral("10.0.0.5");
        p.ssh.port = 22;
        p.ssh.user = QStringLiteral("ops");

        // 1) First command creates session #1; second reuses session #1 via keepAlive.
        const auto r1 = pool.execCommand(p, QStringLiteral("uname"));
        QCOMPARE(r1.stdoutText, QStringLiteral("sess=1:uname"));
        const auto r2 = pool.execCommand(p, QStringLiteral("uptime"));
        QCOMPARE(r2.stdoutText, QStringLiteral("sess=1:uptime"));
        QVERIFY(state->keepAlives.load() >= 1);
        auto st = pool.stats();
        QCOMPARE(st.misses, 1);
        QCOMPARE(st.hits, 1);
        QCOMPARE(st.idleSessions, 1);

        // 2) Stale session throwing on exec triggers transparent one-shot reconnect -> session #2.
        state->throwExecOnceOnReused.store(true);
        const auto r3 = pool.execCommand(p, QStringLiteral("id"));
        QCOMPARE(r3.stdoutText, QStringLiteral("sess=2:id"));
        st = pool.stats();
        QCOMPARE(st.reconnects, 1);

        // 3) keepAlive failure evicts stale session #2 -> creates session #3 cleanly.
        state->failKeepAliveOnFirst.store(true);
        const auto r4 = pool.execCommand(p, QStringLiteral("whoami"));
        QCOMPARE(r4.stdoutText, QStringLiteral("sess=3:whoami"));
        QVERIFY(pool.stats().evictions >= 1);

        // 4) Cancelled command discards the lease so next call gets fresh session #4.
        const auto rCancelled = pool.execCommand(p, QStringLiteral("cancel_mid_run"));
        QVERIFY(rCancelled.cancelled);
        const auto r5 = pool.execCommand(p, QStringLiteral("pwd"));
        QCOMPARE(r5.stdoutText, QStringLiteral("sess=4:pwd"));

        // 5) invalidateProfile while a lease is checked out prevents re-pooling on lease release.
        {
            auto heldLease = pool.acquire(p);
            QVERIFY(heldLease);
            pool.invalidateProfile(p.id);
        }
        QCOMPARE(pool.stats().idleSessions, 0);

        // 6) Host key / credential change produces distinct pool key and never exposes raw secret.
        auto changed = p;
        changed.ssh.password = QStringLiteral("super-secret-value");
        const QString k1 = sshSessionPoolKey(p);
        const QString k2 = sshSessionPoolKey(changed);
        QVERIFY(k1 != k2);
        QVERIFY(!k2.contains(QStringLiteral("super-secret-value")));

        pool.clear();
        QCOMPARE(pool.stats().idleSessions, 0);
        QCOMPARE(state->destroyed.load(), state->created.load());
    }

    void serverToolsStructuredParsersAndDistroProbes() {
        QVERIFY(serverDnsInspectCommand().contains(QStringLiteral("resolv.conf")));
        QVERIFY(serverFirewallInspectCommand().contains(QStringLiteral("ufw")));
        QVERIFY(serverPythonInspectCommand().contains(QStringLiteral("pyenv")));
        QVERIFY(serverUpdatesInspectCommand().contains(QStringLiteral("apt list --upgradable")));

        const QString dnsOut = QStringLiteral(
            "===QUESAIL_DNS_RESOLV===\n"
            "nameserver 1.1.1.1\n"
            "search corp.local\n"
            "===QUESAIL_DNS_RESOLVECTL===\n"
            "Global\n"
            "       DNS Servers: 8.8.8.8\n"
            "Link 2 (eth0)\n"
            "Current DNS Server: 10.0.0.2\n"
            "===QUESAIL_DNS_SCUTIL===\n"
            "resolver #1\n"
            "  nameserver[0] : 192.168.1.1\n");
        const auto dnsEntries = parseDnsInspectOutput(dnsOut);
        QVERIFY(dnsEntries.size() >= 4);
        QCOMPARE(dnsEntries.first().value, QStringLiteral("1.1.1.1"));

        const QString ufwOut = QStringLiteral(
            "===QUESAIL_FW_UFW===\n"
            "Status: active\n"
            "To                         Action      From\n"
            "--                         ------      ----\n"
            "22/tcp                     ALLOW IN    10.0.0.0/8\n");
        const auto fwUfw = parseFirewallInspectOutput(ufwOut);
        QCOMPARE(fwUfw.backend, QStringLiteral("ufw"));
        QCOMPARE(fwUfw.status, QStringLiteral("active"));
        QVERIFY(!fwUfw.requiresPrivilege);
        QCOMPARE(fwUfw.rules.size(), 1);
        QCOMPARE(fwUfw.rules.first().target, QStringLiteral("22/tcp"));

        const auto fwPerm = parseFirewallInspectOutput(QStringLiteral(
            "===QUESAIL_FW_IPTABLES===\n"
            "iptables: Permission denied (you must be root).\n"));
        QCOMPARE(fwPerm.backend, QStringLiteral("iptables"));
        QVERIFY(fwPerm.requiresPrivilege);
        QVERIFY(!fwPerm.privilegeHint.isEmpty());

        const QString pyOut = QStringLiteral(
            "===QUESAIL_PY_BINS===\n"
            "python3\t/usr/bin/python3\tPython 3.12.2\n"
            "===QUESAIL_PY_PYENV===\n"
            "* 3.11.9 (set by /root/.pyenv/version)\n"
            "===QUESAIL_PY_CONDA===\n"
            "base                  *  /opt/conda\n"
            "===QUESAIL_PY_PIP===\n"
            "Package    Version\n"
            "---------- -------\n"
            "fastapi    0.115.0\n");
        const auto py = parsePythonInspectOutput(pyOut);
        QCOMPARE(py.environments.size(), 3);
        QCOMPARE(py.packages.size(), 1);
        QCOMPARE(py.packages.first().name, QStringLiteral("fastapi"));

        const QString aptOut = QStringLiteral(
            "===QUESAIL_DISTRO===\n"
            "PRETTY_NAME=\"Ubuntu 24.04 LTS\"\n"
            "===QUESAIL_UPDATES_MGR:apt===\n"
            "Listing...\n"
            "openssl/noble-updates 3.0.13-0ubuntu3.4 amd64 [upgradable from: 3.0.13-0ubuntu3.1]\n");
        const auto up = parseSystemUpdatesOutput(aptOut);
        QCOMPARE(up.distro, QStringLiteral("Ubuntu 24.04 LTS"));
        QCOMPARE(up.manager, QStringLiteral("apt"));
        QCOMPARE(up.updates.size(), 1);
        QCOMPARE(up.updates.first().package, QStringLiteral("openssl"));
        QCOMPARE(up.updates.first().currentVersion, QStringLiteral("3.0.13-0ubuntu3.1"));

        const auto files = parseServerFileSearchOutput(QStringLiteral("/etc/nginx/nginx.conf\n/etc/hosts\n"));
        QCOMPARE(files.size(), 2);
        QCOMPARE(files.first().directory, QStringLiteral("/etc/nginx"));
        QCOMPARE(files.first().fileName, QStringLiteral("nginx.conf"));
    }
};

QTEST_MAIN(InfraConnectionsTest)
#include "infra_connections_test.moc"
