#include "mq_workbench_pane.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "quesail/database_types.hpp"
#include "quesail/kafka_commands.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/nats_commands.hpp"
#include "quesail/query_service.hpp"
#include "quesail/rabbitmq_commands.hpp"
#include "quesail/rocketmq_commands.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QFrame>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QSignalSpy>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QWaitCondition>

using namespace quesail;

namespace {

ConnectionProfile makeProfile(DatabaseKind kind, const QString &id, bool readOnly = false) {
    ConnectionProfile p;
    p.id = id;
    p.name = QStringLiteral("Test %1").arg(mqProtocolDisplayName(kind));
    p.driver = kind;
    p.host = QStringLiteral("127.0.0.1");
    p.port = kind == DatabaseKind::Kafka ? 19092
           : kind == DatabaseKind::RabbitMq ? 15672
           : kind == DatabaseKind::RocketMq ? 19876
           : 14222;
    p.tls = false;
    p.readOnly = readOnly;
    if (kind == DatabaseKind::RabbitMq)
        p.database = QStringLiteral("/");
    return p;
}

class MockRabbitMqServerThread final : public QThread {
public:
    ~MockRabbitMqServerThread() override { stop(); }

    bool startAndWaitPort(quint16 &portOut) {
        start();
        QMutexLocker lock(&mutex_);
        while (!ready_ && !failed_)
            cond_.wait(&mutex_, 3000);
        portOut = port_;
        return ready_;
    }

    void stop() {
        requestInterruption();
        quit();
        wait(2000);
    }

    QString lastGetAckMode() {
        QMutexLocker lock(&mutex_);
        return lastGetAckMode_;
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
                auto buffer = std::make_shared<QByteArray>();
                connect(sock, &QTcpSocket::readyRead, sock, [this, sock, buffer] {
                    buffer->append(sock->readAll());
                    const int hdrEnd = buffer->indexOf("\r\n\r\n");
                    if (hdrEnd < 0)
                        return;
                    const QByteArray head = buffer->left(hdrEnd);
                    int contentLen = 0;
                    for (const QByteArray &line : head.split('\n')) {
                        if (line.toLower().startsWith("content-length:"))
                            contentLen = line.mid(15).trimmed().toInt();
                    }
                    const int totalLen = hdrEnd + 4 + contentLen;
                    if (buffer->size() < totalLen)
                        return;
                    const QByteArray body = buffer->mid(hdrEnd + 4, contentLen);
                    const QList<QByteArray> parts = head.split('\r').first().split(' ');
                    const QByteArray method = parts.value(0);
                    const QByteArray path = parts.value(1);

                    QByteArray respJson = "{}";
                    if (path == "/api/overview") {
                        respJson = R"({"rabbitmq_version":"4.0.2","cluster_name":"rabbit@mock","object_totals":{"queues":1,"connections":2},"queue_totals":{"messages_ready":1500,"messages_unacknowledged":3},"message_stats":{"publish_details":{"rate":12.0},"deliver_get_details":{"rate":9.5}}})";
                    } else if (path == "/api/vhosts") {
                        respJson = R"([{"name":"/","description":"Default","default_queue_type":"classic","messages":1500,"message_stats":{"publish_details":{"rate":12.0},"deliver_get_details":{"rate":9.5}}}])";
                    } else if (path.startsWith("/api/consumers/")) {
                        respJson = R"({"items":[{"consumer_tag":"ctag-1","queue":{"name":"orders.q"},"channel_details":{"connection_name":"conn-1","name":"ch-1"},"prefetch_count":16,"ack_required":true,"active":true,"activity_status":"up"}],"page_count":1})";
                    } else if (path.startsWith("/api/queues/%2F/orders.q/get") && method == "POST") {
                        const auto reqObj = QJsonDocument::fromJson(body).object();
                        {
                            QMutexLocker lock(&mutex_);
                            lastGetAckMode_ = reqObj.value(QStringLiteral("ackmode")).toString();
                        }
                        const QByteArray payload1 = QByteArrayLiteral("{\"orderId\":101,\"status\":\"paid\"}");
                        const QByteArray payload2 = QByteArrayLiteral("plain-text-heartbeat");
                        const QJsonArray arr{
                            QJsonObject{
                                {QStringLiteral("routing_key"), QStringLiteral("order.paid")},
                                {QStringLiteral("exchange"), QStringLiteral("orders.ex")},
                                {QStringLiteral("redelivered"), false},
                                {QStringLiteral("payload"), QString::fromLatin1(payload1.toBase64())},
                                {QStringLiteral("payload_encoding"), QStringLiteral("base64")},
                                {QStringLiteral("payload_bytes"), payload1.size()},
                                {QStringLiteral("properties"), QJsonObject{
                                    {QStringLiteral("message_id"), QStringLiteral("msg-101")},
                                    {QStringLiteral("headers"), QJsonObject{{QStringLiteral("x-trace"), QStringLiteral("tr-1")}}}
                                }}
                            },
                            QJsonObject{
                                {QStringLiteral("routing_key"), QStringLiteral("order.ping")},
                                {QStringLiteral("exchange"), QStringLiteral("orders.ex")},
                                {QStringLiteral("redelivered"), true},
                                {QStringLiteral("payload"), QString::fromLatin1(payload2.toBase64())},
                                {QStringLiteral("payload_encoding"), QStringLiteral("base64")},
                                {QStringLiteral("payload_bytes"), payload2.size()},
                                {QStringLiteral("properties"), QJsonObject{{QStringLiteral("message_id"), QStringLiteral("msg-102")}}}
                            }
                        };
                        respJson = QJsonDocument(arr).toJson(QJsonDocument::Compact);
                    } else if (path == "/api/queues/%2F/orders.q") {
                        respJson = R"({"name":"orders.q","vhost":"/","type":"classic","arguments":{},"effective_policy_definition":{}})";
                    } else if (path.startsWith("/api/queues/")) {
                        respJson = R"({"items":[{"name":"orders.q","type":"classic","vhost":"/","node":"rabbit@node1","messages_ready":1500,"messages_unacknowledged":3,"consumers":1,"message_stats":{"publish_details":{"rate":12.0},"deliver_get_details":{"rate":9.5}},"state":"running"}],"page_count":1})";
                    }

                    const QByteArray http =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/json\r\n"
                        "Connection: close\r\n"
                        "Content-Length: " + QByteArray::number(respJson.size()) + "\r\n\r\n" + respJson;
                    sock->write(http);
                    sock->flush();
                    sock->disconnectFromHost();
                });
            }
        });

        exec();
    }

private:
    QMutex mutex_;
    QWaitCondition cond_;
    quint16 port_ = 0;
    bool ready_ = false;
    bool failed_ = false;
    QString lastGetAckMode_;
};

} // namespace

class MqWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void supportsMqProtocols() {
        QVERIFY(supportsMqWorkbench(DatabaseKind::Kafka));
        QVERIFY(supportsMqWorkbench(DatabaseKind::RabbitMq));
        QVERIFY(supportsMqWorkbench(DatabaseKind::RocketMq));
        QVERIFY(supportsMqWorkbench(DatabaseKind::Nats));

        QVERIFY(!supportsMqWorkbench(DatabaseKind::MySQL));
        QVERIFY(!supportsMqWorkbench(DatabaseKind::PostgreSQL));
        QVERIFY(!supportsMqWorkbench(DatabaseKind::MongoDb));
        QVERIFY(!supportsMqWorkbench(DatabaseKind::Redis));
        QVERIFY(!supportsMqWorkbench(DatabaseKind::Unknown));

        QCOMPARE(mqProtocolDisplayName(DatabaseKind::Kafka), QStringLiteral("Kafka"));
        QCOMPARE(mqProtocolDisplayName(DatabaseKind::RabbitMq), QStringLiteral("RabbitMQ"));
        QCOMPARE(mqProtocolDisplayName(DatabaseKind::RocketMq), QStringLiteral("RocketMQ"));
        QCOMPARE(mqProtocolDisplayName(DatabaseKind::Nats), QStringLiteral("NATS JetStream"));
    }

    void kafkaCommandBuildersAndSafePreview() {
        const auto statusCmd = buildKafkaStatusCommand();
        QVERIFY(statusCmd.valid);
        QCOMPARE(statusCmd.command.value(QStringLiteral("operation")).toString(), QStringLiteral("status"));

        const auto topicsCmd = buildKafkaTopicsCommand();
        QVERIFY(topicsCmd.valid);
        QCOMPARE(topicsCmd.command.value(QStringLiteral("operation")).toString(), QStringLiteral("topics"));

        const auto partCmd = buildKafkaPartitionsCommand(QStringLiteral("orders.events"));
        QVERIFY(partCmd.valid);
        QCOMPARE(partCmd.command.value(QStringLiteral("operation")).toString(), QStringLiteral("partitions"));

        QVERIFY(!buildKafkaPartitionsCommand(QStringLiteral("..")).valid);

        const auto groupsCmd = buildKafkaGroupsCommand();
        QVERIFY(groupsCmd.valid);
        const auto lagCmd = buildKafkaLagCommand(QStringLiteral("billing-cg"));
        QVERIFY(lagCmd.valid);
        QCOMPARE(lagCmd.command.value(QStringLiteral("group")).toString(), QStringLiteral("billing-cg"));

        // Safe non-committing Kafka preview: no group field, ephemeralReadOnly == true, parses via parseKafkaCommand.
        MqKafkaPreviewSpec previewSpec;
        previewSpec.topic = QStringLiteral("orders.events");
        previewSpec.partition = 2;
        previewSpec.mode = MqKafkaPreviewMode::Offset;
        previewSpec.offset = 42;
        previewSpec.key = QStringLiteral("ord-99");
        const auto previewCmd = buildKafkaPreviewCommand(previewSpec);
        QVERIFY(previewCmd.valid);
        QVERIFY(!previewCmd.writes);
        QVERIFY(previewCmd.ephemeralReadOnly);
        QVERIFY(!previewCmd.command.contains(QStringLiteral("group")));
        QCOMPARE(previewCmd.command.value(QStringLiteral("operation")).toString(), QStringLiteral("preview"));
        QCOMPARE(previewCmd.command.value(QStringLiteral("offset")).toString(), QStringLiteral("42"));

        const ConnectionProfile rwProfile = makeProfile(DatabaseKind::Kafka, QStringLiteral("k-rw"), false);
        const KafkaCommand parsedPreview = parseKafkaCommand(rwProfile, previewCmd.commandText);
        QCOMPARE(parsedPreview.operation, KafkaCommand::Operation::Preview);
        QCOMPARE(parsedPreview.partition, 2);
        QCOMPARE(parsedPreview.offset, qint64(42));

        // Latest / Timestamp modes
        MqKafkaPreviewSpec latestSpec;
        latestSpec.topic = QStringLiteral("orders.events");
        latestSpec.mode = MqKafkaPreviewMode::Latest;
        latestSpec.seconds = 120; // Clamped to 60
        const auto latestCmd = buildKafkaPreviewCommand(latestSpec);
        QVERIFY(latestCmd.valid);
        QVERIFY(latestCmd.ephemeralReadOnly);
        QVERIFY(!latestCmd.command.contains(QStringLiteral("group")));
        QCOMPARE(latestCmd.command.value(QStringLiteral("operation")).toString(), QStringLiteral("subscribe"));
        QCOMPARE(latestCmd.command.value(QStringLiteral("seconds")).toInt(), 60);
        const KafkaCommand parsedSub = parseKafkaCommand(rwProfile, latestCmd.commandText);
        QCOMPARE(parsedSub.operation, KafkaCommand::Operation::Subscribe);
        QVERIFY(parsedSub.latest);

        MqKafkaPreviewSpec badWindowSpec;
        badWindowSpec.topic = QStringLiteral("orders.events");
        badWindowSpec.mode = MqKafkaPreviewMode::Timestamp;
        badWindowSpec.startUtcMs = 2000;
        badWindowSpec.endUtcMs = 1000;
        QVERIFY(!buildKafkaPreviewCommand(badWindowSpec).valid);

        // Publish & CreateTopic readOnly guards
        MqKafkaPublishSpec pubSpec;
        pubSpec.topic = QStringLiteral("orders.events");
        pubSpec.partition = 1;
        pubSpec.key = QStringLiteral("k1");
        pubSpec.headersJson = QStringLiteral("{\"x-src\":\"test\"}");
        pubSpec.payload = QStringLiteral("{\"ok\":true}");
        QVERIFY(!buildKafkaPublishCommand(true, pubSpec).valid);
        const auto pubCmd = buildKafkaPublishCommand(false, pubSpec);
        QVERIFY(pubCmd.valid);
        QVERIFY(pubCmd.writes);
        const KafkaCommand parsedPub = parseKafkaCommand(rwProfile, pubCmd.commandText);
        QCOMPARE(parsedPub.operation, KafkaCommand::Operation::Publish);
        QCOMPARE(parsedPub.topic, QStringLiteral("orders.events"));

        MqKafkaCreateTopicSpec createSpec;
        createSpec.topic = QStringLiteral("new.topic");
        createSpec.partitions = 6;
        createSpec.replicationFactor = 1;
        createSpec.configsText = QStringLiteral("retention.ms=604800000\ncleanup.policy=delete");
        QVERIFY(!buildKafkaCreateTopicCommand(true, createSpec).valid);
        createSpec.replicationFactor = 0;
        QVERIFY(!buildKafkaCreateTopicCommand(false, createSpec).valid);
        createSpec.replicationFactor = 1;
        const auto createCmd = buildKafkaCreateTopicCommand(false, createSpec);
        QVERIFY(createCmd.valid);
        const KafkaCommand parsedCreate = parseKafkaCommand(rwProfile, createCmd.commandText);
        QCOMPARE(parsedCreate.operation, KafkaCommand::Operation::CreateTopic);
        QCOMPARE(parsedCreate.partitions, 6);
    }

    void rabbitMqCommandBuildersAndAckModes() {
        QVERIFY(buildRabbitMqOverviewCommand().valid);
        QVERIFY(buildRabbitMqVhostsCommand().valid);
        QVERIFY(buildRabbitMqExchangesCommand(QStringLiteral("/prod")).valid);
        QVERIFY(buildRabbitMqQueuesCommand(QStringLiteral("/")).valid);
        QVERIFY(buildRabbitMqBindingsCommand(QStringLiteral("/")).valid);
        QVERIFY(buildRabbitMqConsumersCommand(QStringLiteral("/")).valid);

        // Default ackmode must be ack_requeue_true.
        MqRabbitMqPreviewSpec previewSpec;
        previewSpec.vhost = QStringLiteral("/app");
        previewSpec.queue = QStringLiteral("orders.q");
        previewSpec.count = 15;
        QCOMPARE(previewSpec.ackMode, RabbitMqAckMode::AckRequeueTrue);

        const auto defaultPreview = buildRabbitMqPreviewCommand(false, previewSpec);
        QVERIFY(defaultPreview.valid);
        QVERIFY(!defaultPreview.writes);
        QCOMPARE(defaultPreview.httpPath, QByteArray("/api/queues/%2Fapp/orders.q/get"));
        QCOMPARE(defaultPreview.httpBody.value(QStringLiteral("ackmode")).toString(), QStringLiteral("ack_requeue_true"));
        const auto parsedMsg = parseRabbitMqMessageCommand(false, defaultPreview.command, QueryLimits{});
        QCOMPARE(parsedMsg.operation, RabbitMqMessageCommand::Operation::Preview);
        QCOMPARE(parsedMsg.body.value(QStringLiteral("count")).toInt(), 15);

        // Reject ack_requeue_false in readOnly mode; allow in read-write mode.
        previewSpec.ackMode = RabbitMqAckMode::AckRequeueFalse;
        QVERIFY(!buildRabbitMqPreviewCommand(true, previewSpec).valid);
        const auto destructivePreview = buildRabbitMqPreviewCommand(false, previewSpec);
        QVERIFY(destructivePreview.valid);
        QVERIFY(destructivePreview.writes);
        QCOMPARE(destructivePreview.httpBody.value(QStringLiteral("ackmode")).toString(), QStringLiteral("ack_requeue_false"));

        // Explicit reject_requeue_true
        previewSpec.ackMode = RabbitMqAckMode::RejectRequeueTrue;
        const auto rejectPreview = buildRabbitMqPreviewCommand(true, previewSpec);
        QVERIFY(rejectPreview.valid);
        QVERIFY(!rejectPreview.writes);
        QCOMPARE(rejectPreview.httpBody.value(QStringLiteral("ackmode")).toString(), QStringLiteral("reject_requeue_true"));

        // Publish
        MqRabbitMqPublishSpec pubSpec;
        pubSpec.vhost = QStringLiteral("/");
        pubSpec.exchange = QString(); // defaults to amq.default
        pubSpec.routingKey = QStringLiteral("orders.q");
        pubSpec.headersJson = QStringLiteral("{\"x-app\":\"quesail\"}");
        pubSpec.payload = QStringLiteral("{\"hello\":1}");
        QVERIFY(!buildRabbitMqPublishCommand(true, pubSpec).valid);
        const auto pubCmd = buildRabbitMqPublishCommand(false, pubSpec);
        QVERIFY(pubCmd.valid);
        QCOMPARE(pubCmd.httpPath, QByteArray("/api/exchanges/%2F/amq.default/publish"));
        const auto parsedPub = parseRabbitMqMessageCommand(false, pubCmd.command, QueryLimits{});
        QCOMPARE(parsedPub.operation, RabbitMqMessageCommand::Operation::Publish);
    }

    void rocketMqAndNatsCommandBuilders() {
        QVERIFY(buildRocketMqStatusCommand().valid);
        QVERIFY(buildRocketMqTopicsCommand().valid);
        QVERIFY(buildRocketMqTopicQueuesCommand(QStringLiteral("OrderTopic")).valid);
        QVERIFY(buildRocketMqGroupsCommand().valid);
        QVERIFY(buildRocketMqOffsetsCommand(QStringLiteral("OrderTopic"), QStringLiteral("OrderGroup")).valid);
        QVERIFY(!buildRocketMqOffsetsCommand(QString(), QString()).valid);

        MqRocketMqPreviewSpec rPrev;
        rPrev.topic = QStringLiteral("OrderTopic");
        rPrev.mode = RocketMqMessageQueryMode::ByKey;
        rPrev.key = QStringLiteral("ORD-1001");
        const auto byKeyCmd = buildRocketMqPreviewCommand(rPrev);
        QVERIFY(byKeyCmd.valid);
        QCOMPARE(byKeyCmd.command.value(QStringLiteral("op")).toString(), QStringLiteral("messages"));

        rPrev.mode = RocketMqMessageQueryMode::ByMsgId;
        rPrev.broker = QStringLiteral("broker-a");
        rPrev.msgId = QStringLiteral("0A00000100002A9F0000000000000123");
        const auto byMsgIdCmd = buildRocketMqPreviewCommand(rPrev);
        QVERIFY(byMsgIdCmd.valid);
        const auto parsedRocketPreview = parseRocketMqMessageCommand(false, byMsgIdCmd.command);
        QCOMPARE(parsedRocketPreview.operation, RocketMqMessageCommand::Operation::Preview);

        MqRocketMqPublishSpec rPub;
        rPub.topic = QStringLiteral("RMQ_SYS_TRANS_HALF_TOPIC");
        rPub.broker = QStringLiteral("broker-a");
        rPub.payload = QStringLiteral("{\"x\":1}");
        QVERIFY(!buildRocketMqPublishCommand(false, rPub).valid);
        rPub.topic = QStringLiteral("OrderTopic");
        QVERIFY(!buildRocketMqPublishCommand(true, rPub).valid);
        const auto rPubCmd = buildRocketMqPublishCommand(false, rPub);
        QVERIFY(rPubCmd.valid);
        QCOMPARE(parseRocketMqMessageCommand(false, rPubCmd.command).operation,
                 RocketMqMessageCommand::Operation::Publish);

        // NATS
        QVERIFY(buildNatsInfoCommand().valid);
        QVERIFY(buildNatsStreamsCommand(0).valid);
        QVERIFY(buildNatsConsumersCommand(QStringLiteral("ORDERS")).valid);
        QVERIFY(buildNatsConsumerInfoCommand(QStringLiteral("ORDERS"), QStringLiteral("billing")).valid);

        MqNatsPreviewSpec nPrev;
        nPrev.stream = QStringLiteral("ORDERS");
        nPrev.subject = QStringLiteral("orders.created");
        nPrev.sequence = 10;
        nPrev.count = 500; // clamped to 100 for driver
        const auto nPrevCmd = buildNatsPreviewCommand(nPrev);
        QVERIFY(nPrevCmd.valid);
        QCOMPARE(parseNatsMessageCommand(false, nPrevCmd.command).count, 100);

        MqNatsPublishSpec nPub;
        nPub.stream = QStringLiteral("ORDERS");
        nPub.subject = QStringLiteral("$SYS.bad");
        nPub.payload = QStringLiteral("{\"ok\":1}");
        QVERIFY(!buildNatsPublishCommand(false, nPub).valid);
        nPub.subject = QStringLiteral("orders.created");
        nPub.headersJson = QStringLiteral("{\"X-Env\":\"prod\"}");
        QVERIFY(!buildNatsPublishCommand(true, nPub).valid);
        const auto nPubCmd = buildNatsPublishCommand(false, nPub);
        QVERIFY(nPubCmd.valid);
        QCOMPARE(parseNatsMessageCommand(false, nPubCmd.command).operation,
                 NatsMessageCommand::Operation::Publish);
        QVERIFY(nPubCmd.httpBody.value(QStringLiteral("wirePreview")).toString().startsWith(QStringLiteral("HPUB ")));

        // Batch bounds 1..200
        QString batchErr;
        QVERIFY(!validateMqBatchCount(0, &batchErr));
        QVERIFY(!validateMqBatchCount(201, &batchErr));
        QVERIFY(validateMqBatchCount(1, &batchErr));
        QVERIFY(validateMqBatchCount(200, &batchErr));
    }

    void lagAggregationJsonFormattingAnd500Bounds() {
        QueryResult kafkaLagRes;
        kafkaLagRes.columns = {
            QStringLiteral("Topic"), QStringLiteral("Partition"), QStringLiteral("Leader Broker"),
            QStringLiteral("已提交位点"), QStringLiteral("最新位点"), QStringLiteral("积压")
        };
        kafkaLagRes.rows = {
            {QStringLiteral("orders"), 0, QStringLiteral("10.0.0.1:9092"), qint64(100), qint64(150), qint64(50)},
            {QStringLiteral("orders"), 1, QStringLiteral("10.0.0.2:9092"), qint64(200), qint64(1450), qint64(1250)},
        };
        const auto lagRows = parseMqConsumerLagResult(DatabaseKind::Kafka, QStringLiteral("cg-1"), kafkaLagRes);
        QCOMPARE(lagRows.size(), 2);
        const auto summary = summarizeMqLag(lagRows, 1000);
        QCOMPARE(summary.totalLag, qint64(1300));
        QCOMPARE(summary.maxLag, qint64(1250));
        QCOMPARE(summary.highLagRows, 1);
        QVERIFY(summary.highLagWarning);

        bool isJson = false;
        const QString pretty = formatPrettyJsonOrRaw(QStringLiteral("{\"a\":1,\"b\":[2,3]}"), &isJson);
        QVERIFY(isJson);
        QVERIFY(pretty.contains(QLatin1Char('\n')));
        QCOMPARE(formatPrettyJsonOrRaw(QStringLiteral("not-json"), &isJson), QStringLiteral("not-json"));
        QVERIFY(!isJson);

        // Enforce 500-message bound on response parser.
        QueryResult hugeKafkaRes;
        for (int i = 0; i < 650; ++i) {
            hugeKafkaRes.rows.append({
                0,
                qint64(i),
                qint64(1700000000000LL + i),
                QStringLiteral("key-%1").arg(i),
                QStringLiteral("{\"seq\":%1}").arg(i)
            });
        }
        const auto parsed = parseMqMessagesResult(DatabaseKind::Kafka, hugeKafkaRes);
        QCOMPARE(parsed.totalInputRows, 650);
        QCOMPARE(parsed.messages.size(), kMaxMqMessages);
        QVERIFY(parsed.truncated);

        const auto filtered = filterMqMessages(parsed.messages, QStringLiteral("key-499"), true, false, false, false);
        QCOMPARE(filtered.size(), 1);
        QCOMPARE(filtered.first().offsetOrSeq, qint64(499));
    }

    void workbenchPaneProtocolsReadOnlyMenusSessionAndThemes() {
        QueryService service;
        const QList<DatabaseKind> kinds{
            DatabaseKind::Kafka,
            DatabaseKind::RabbitMq,
            DatabaseKind::RocketMq,
            DatabaseKind::Nats
        };

        for (const DatabaseKind kind : kinds) {
            const ConnectionProfile rw = makeProfile(kind, QStringLiteral("id-") + databaseKindKey(kind), false);
            QString drafted;
            MqWorkbenchPane wb(
                rw,
                service,
                [rw] { return std::optional<ConnectionProfile>(rw); },
                [&](const QString &d) { drafted = d; },
                [] {});
            wb.resize(1100, 760);
            wb.show();

            auto *tabs = wb.findChild<QTabWidget *>(QStringLiteral("mqWorkbenchTabs"));
            auto *badge = wb.findChild<QLabel *>(QStringLiteral("mqProtocolBadge"));
            auto *vhostSelect = wb.findChild<QWidget *>(QStringLiteral("mqVhostSelect"));
            auto *createTopicBtn = wb.findChild<QToolButton *>(QStringLiteral("mqCreateTopicBtn"));
            auto *topicsTable = wb.findChild<QTableWidget *>(QStringLiteral("mqTopicsTable"));
            auto *pubGenBtn = wb.findChild<QToolButton *>(QStringLiteral("mqPubGenerateDataBtn"));
            auto *openQueryBtn = wb.findChild<QToolButton *>(QStringLiteral("mqWorkbenchOpenQuery"));
            QVERIFY(tabs && tabs->count() == 4);
            QVERIFY(badge && badge->text() == mqProtocolDisplayName(kind));
            QVERIFY(vhostSelect && createTopicBtn && topicsTable && pubGenBtn && openQueryBtn);

            QCOMPARE(vhostSelect->isVisibleTo(&wb), kind == DatabaseKind::RabbitMq);
            QCOMPARE(createTopicBtn->isVisibleTo(&wb), kind == DatabaseKind::Kafka);

            // Tab switching & target propagation
            wb.openSection(QStringLiteral("messages"), QStringLiteral("orders.events"));
            QCOMPARE(tabs->currentIndex(), 1);
            QCOMPARE(wb.currentTarget(), QStringLiteral("orders.events"));

            wb.openSection(QStringLiteral("groups"), QStringLiteral("orders.events"));
            QCOMPARE(tabs->currentIndex(), 2);

            wb.openSection(QStringLiteral("publish"), QStringLiteral("orders.events"));
            QCOMPARE(tabs->currentIndex(), 3);

            // generateDataRequested signal from publish button
            QSignalSpy genSpy(&wb, &MqWorkbenchPane::generateDataRequested);
            pubGenBtn->click();
            QCOMPARE(genSpy.size(), 1);
            QCOMPARE(genSpy.first().at(0).toString(), QStringLiteral("orders.events"));

            // Open query draft callback
            openQueryBtn->click();
            QVERIFY(!drafted.trimmed().isEmpty());

            // Context menu on topics table
            bool menuShown = false;
            QTimer::singleShot(0, &wb, [&] {
                if (auto *menu = wb.findChild<QMenu *>(QStringLiteral("mqTopicsContextMenu"))) {
                    menuShown = !menu->actions().isEmpty();
                    menu->close();
                }
            });
            QContextMenuEvent ctxEv(QContextMenuEvent::Mouse, QPoint(4, 4),
                                    topicsTable->viewport()->mapToGlobal(QPoint(4, 4)));
            QApplication::sendEvent(topicsTable->viewport(), &ctxEv);
            QVERIFY(menuShown);

            // sessionState & restoreView round-trip
            const QJsonObject saved = wb.sessionState();
            QCOMPARE(saved.value(QStringLiteral("kind")).toString(), QStringLiteral("mqWorkbench"));
            QCOMPARE(saved.value(QStringLiteral("activeTab")).toInt(), 3);
            QCOMPARE(saved.value(QStringLiteral("target")).toString(), QStringLiteral("orders.events"));

            MqWorkbenchPane restored(
                rw,
                service,
                [rw] { return std::optional<ConnectionProfile>(rw); },
                nullptr,
                [] {});
            restored.restoreView(saved);
            auto *restoredTabs = restored.findChild<QTabWidget *>(QStringLiteral("mqWorkbenchTabs"));
            QVERIFY(restoredTabs);
            QCOMPARE(restoredTabs->currentIndex(), 3);
            QCOMPARE(restored.currentTarget(), QStringLiteral("orders.events"));

            // Read-only guards
            const ConnectionProfile ro = makeProfile(kind, QStringLiteral("ro-") + databaseKindKey(kind), true);
            MqWorkbenchPane roPane(
                ro,
                service,
                [ro] { return std::optional<ConnectionProfile>(ro); },
                nullptr,
                [] {});
            roPane.show();
            auto *roBadge = roPane.findChild<QLabel *>(QStringLiteral("mqReadOnlyBadge"));
            auto *roCreateBtn = roPane.findChild<QToolButton *>(QStringLiteral("mqCreateTopicBtn"));
            auto *roSendBtn = roPane.findChild<QToolButton *>(QStringLiteral("mqPubSendBtn"));
            auto *roBatchSpin = roPane.findChild<QWidget *>(QStringLiteral("mqPubBatchCountInput"));
            QVERIFY(roBadge && roBadge->isVisibleTo(&roPane));
            QVERIFY(roCreateBtn && !roCreateBtn->isEnabled());
            QVERIFY(roSendBtn && !roSendBtn->isEnabled());
            QVERIFY(roBatchSpin && !roBatchSpin->isEnabled());

            if (kind == DatabaseKind::RabbitMq) {
                auto *ackSelect = roPane.findChild<QComboBox *>(QStringLiteral("mqRabbitAckModeSelect"));
                QVERIFY(ackSelect);
                auto *model = qobject_cast<QStandardItemModel *>(ackSelect->model());
                QVERIFY(model);
                for (int i = 0; i < ackSelect->count(); ++i) {
                    if (ackSelect->itemData(i).toString() == QLatin1String("ack_requeue_false"))
                        QVERIFY(!model->item(i)->isEnabled());
                }
            }

            // Theme refresh across built-in themes
            for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                           QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
                quesail::setCurrentThemeId(themeId);
                quesail::ui::notifyThemeRefreshes();
                QVERIFY(!wb.styleSheet().isEmpty());
            }
            quesail::setCurrentThemeId(QStringLiteral("light"));
            quesail::ui::notifyThemeRefreshes();

            wb.disconnect();
            restored.disconnect();
            roPane.disconnect();
        }
    }

    void rabbitMqLoopbackEndToEndWorkbenchFlow() {
        MockRabbitMqServerThread server;
        quint16 port = 0;
        QVERIFY(server.startAndWaitPort(port));

        ConnectionProfile profile = makeProfile(DatabaseKind::RabbitMq, QStringLiteral("rmq-mock"), false);
        profile.port = port;
        profile.user = QStringLiteral("guest");
        profile.password = QStringLiteral("guest");

        QueryService service;
        MqWorkbenchPane wb(
            profile,
            service,
            [profile] { return std::optional<ConnectionProfile>(profile); },
            nullptr,
            [] {});
        wb.resize(1100, 760);
        wb.show();

        wb.openSection(QStringLiteral("overview"));
        auto *topicsTable = wb.findChild<QTableWidget *>(QStringLiteral("mqTopicsTable"));
        auto *cardTopicsFrame = wb.findChild<QFrame *>(QStringLiteral("mqCardTopics"));
        QVERIFY(cardTopicsFrame);
        auto *cardTopics = cardTopicsFrame->findChildren<QLabel *>().last();
        auto *lagBadge = wb.findChild<QLabel *>(QStringLiteral("mqLagWarningBadge"));
        QVERIFY(topicsTable && cardTopics && lagBadge);

        QTRY_COMPARE_WITH_TIMEOUT(topicsTable->rowCount(), 1, 5000);
        QCOMPARE(topicsTable->item(0, 0)->text(), QStringLiteral("orders.q"));
        QCOMPARE(cardTopics->text(), QStringLiteral("1"));
        QVERIFY(lagBadge->text().contains(QStringLiteral("1500")));

        // Fetch messages with default ack_requeue_true and inspect JSON + filter
        wb.openSection(QStringLiteral("messages"), QStringLiteral("orders.q"));
        auto *messagesTable = wb.findChild<QTableWidget *>(QStringLiteral("mqMessagesTable"));
        auto *bodyEditor = wb.findChild<SqlEditor *>(QStringLiteral("mqMsgBodyEditor"));
        auto *filterInput = wb.findChild<QLineEdit *>(QStringLiteral("mqMsgFilterInput"));
        QVERIFY(messagesTable && bodyEditor && filterInput);

        QTRY_COMPARE_WITH_TIMEOUT(messagesTable->rowCount(), 2, 5000);
        QCOMPARE(server.lastGetAckMode(), QStringLiteral("ack_requeue_true"));
        QVERIFY(bodyEditor->toPlainText().contains(QStringLiteral("\"orderId\": 101")));

        filterInput->setText(QStringLiteral("heartbeat"));
        QCOMPARE(messagesTable->rowCount(), 1);
        QCOMPARE(bodyEditor->toPlainText(), QStringLiteral("plain-text-heartbeat"));

        wb.disconnect();
        service.disconnectProfile(profile.id);
        server.stop();
    }
};

QTEST_MAIN(MqWorkbenchTest)
#include "mq_workbench_test.moc"
