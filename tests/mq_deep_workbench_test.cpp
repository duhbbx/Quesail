// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mq_mqtt_live_pane.hpp"
#include "mq_topology_dlq_dialog.hpp"
#include "quesail/mq_payload_codec.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <QVector>

using namespace quesail;

namespace {

QByteArray rawZlibCompress(const QByteArray &plain) {
    // qCompress prepends a 4-byte big-endian uncompressed length header before the zlib stream.
    const QByteArray qt = qCompress(plain, 6);
    return qt.mid(4);
}

QByteArray buildSampleProtobuf() {
    // field #1 (varint): 150 -> 08 96 01
    // field #2 (len-delimited string): "hello" -> 12 05 "hello"
    // field #3 (nested message): { field #1 (varint): 7 } -> 1a 02 08 07
    QByteArray pb;
    pb.append("\x08\x96\x01", 3);
    pb.append("\x12\x05hello", 7);
    pb.append("\x1a\x02\x08\x07", 4);
    return pb;
}

QByteArray buildSampleMsgPack() {
    // fixmap(6):
    //   "id": 42
    //   "neg": -5
    //   "ok": true
    //   "nil": null
    //   "arr": [1, "hi", false]
    //   "name": "quesail"
    QByteArray mp;
    mp.append(static_cast<char>(0x86)); // fixmap(6)
    mp.append(static_cast<char>(0xA2)); mp.append("id", 2);
    mp.append(static_cast<char>(42));
    mp.append(static_cast<char>(0xA3)); mp.append("neg", 3);
    mp.append(static_cast<char>(0xFB)); // -5
    mp.append(static_cast<char>(0xA2)); mp.append("ok", 2);
    mp.append(static_cast<char>(0xC3)); // true
    mp.append(static_cast<char>(0xA3)); mp.append("nil", 3);
    mp.append(static_cast<char>(0xC0)); // nil
    mp.append(static_cast<char>(0xA3)); mp.append("arr", 3);
    mp.append(static_cast<char>(0x93)); // fixarray(3)
    mp.append(static_cast<char>(1));
    mp.append(static_cast<char>(0xA2)); mp.append("hi", 2);
    mp.append(static_cast<char>(0xC2)); // false
    mp.append(static_cast<char>(0xA4)); mp.append("name", 4);
    mp.append(static_cast<char>(0xA7)); mp.append("quesail", 7);
    return mp;
}

} // namespace

class MqDeepWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void zlibDecompressionAndBounds();
    void protobufWireDecoding();
    void msgPackDecodingAndBounds();
    void hexDumpFormatting();
    void autoDecodeModes();
    void mqttTopicTreeHierarchy();
    void rabbitMqTopologyAndDlqBuilders();
    void rocketMqDlqAndTraceBuilders();
    void natsStreamConfigBuilder();
    void cloudMqCommandBuilders();
    void mqttDebuggerDialogSmoke();
    void liveTailDialogRingBufferSmoke();
    void topologyDlqDialogSmoke();
};

void MqDeepWorkbenchTest::zlibDecompressionAndBounds() {
    const QByteArray plain = QByteArrayLiteral("{\"event\":\"order.created\",\"items\":[1,2,3]}");
    const QByteArray compressed = rawZlibCompress(plain);

    QString fmt;
    bool truncated = false;
    QString err;
    const QByteArray out = decompressMqPayload(compressed, &fmt, &truncated, &err);
    QCOMPARE(fmt, QStringLiteral("zlib"));
    QVERIFY(!truncated);
    QVERIFY(err.isEmpty());
    QCOMPARE(out, plain);

    // Uncompressed payload passes through untouched.
    const QByteArray passthrough = decompressMqPayload(plain, &fmt, &truncated, &err);
    QVERIFY(fmt.isEmpty());
    QCOMPARE(passthrough, plain);

    // Corrupted zlib header reports error without crashing.
    const QByteArray corrupt("\x78\x9c\xff\xff\xff\xff", 6);
    const QByteArray badOut = decompressMqPayload(corrupt, &fmt, &truncated, &err);
    QCOMPARE(fmt, QStringLiteral("zlib"));
    QVERIFY(badOut.isEmpty() || !err.isEmpty());

    // Bounded decompression safety check: payload expanding > 4 MiB truncates safely.
    const QByteArray huge(kMaxMqDecompressedBytes + 65536, 'A');
    const QByteArray hugeZ = rawZlibCompress(huge);
    const QByteArray bounded = decompressMqPayload(hugeZ, &fmt, &truncated, &err);
    QVERIFY(err.isEmpty());
    QVERIFY(truncated);
    QVERIFY(bounded.size() <= kMaxMqDecompressedBytes);
}

void MqDeepWorkbenchTest::protobufWireDecoding() {
    const QString text = decodeProtobufWirePreview(buildSampleProtobuf(), 4);
    QVERIFY(text.contains(QStringLiteral("#1")));
    QVERIFY(text.contains(QStringLiteral("150")));
    QVERIFY(text.contains(QStringLiteral("hello")));
    QVERIFY(text.contains(QStringLiteral("#3")));
    QVERIFY(text.contains(QStringLiteral("7")));

    // Truncated varint reports readable error.
    const QString errText = decodeProtobufWirePreview(QByteArray("\x08\x96", 2), 4);
    QVERIFY(errText.contains(QStringLiteral("失败")));
}

void MqDeepWorkbenchTest::msgPackDecodingAndBounds() {
    QString err;
    const QString decoded = decodeMsgPackPreview(buildSampleMsgPack(), &err);
    QVERIFY(err.isEmpty());
    QVERIFY(decoded.contains(QStringLiteral("\"id\": 42")));
    QVERIFY(decoded.contains(QStringLiteral("\"neg\": -5")));
    QVERIFY(decoded.contains(QStringLiteral("\"ok\": true")));
    QVERIFY(decoded.contains(QStringLiteral("\"nil\": null")));
    QVERIFY(decoded.contains(QStringLiteral("\"name\": \"quesail\"")));

    // Truncated str8 fails cleanly.
    const QByteArray bad("\xD9\x20" "abc", 5);
    const QString badOut = decodeMsgPackPreview(bad, &err);
    QVERIFY(badOut.isEmpty());
    QVERIFY(!err.isEmpty());

    // Crafted huge array length rejected immediately without excessive allocation.
    const QByteArray bomb("\xDD\xFF\xFF\xFF\xFF", 5);
    const QString bombOut = decodeMsgPackPreview(bomb, &err);
    QVERIFY(bombOut.isEmpty());
    QVERIFY(!err.isEmpty());
}

void MqDeepWorkbenchTest::hexDumpFormatting() {
    const QByteArray data("ABC0123456789xyz\x00\x01\x7f", 19);
    const QString dump = formatMqPayloadHex(data, 64);
    QVERIFY(dump.contains(QStringLiteral("00000000")));
    QVERIFY(dump.contains(QStringLiteral("41 42 43")));
    QVERIFY(dump.contains(QStringLiteral("ABC0123456789xyz")));

    const QByteArray longer(128, 'Z');
    const QString truncatedDump = formatMqPayloadHex(longer, 32);
    QVERIFY(truncatedDump.contains(QStringLiteral("已截断")));
}

void MqDeepWorkbenchTest::autoDecodeModes() {
    QString detected;
    const QString zJson = autoDecodeMqPayload(rawZlibCompress(QByteArrayLiteral("{\"a\":1}")),
                                              QStringLiteral("auto"), &detected);
    QCOMPARE(detected, QStringLiteral("zlib+json"));
    QVERIFY(zJson.contains(QStringLiteral("\"a\": 1")));

    const QString mp = autoDecodeMqPayload(buildSampleMsgPack(), QStringLiteral("auto"), &detected);
    QCOMPARE(detected, QStringLiteral("msgpack"));
    QVERIFY(mp.contains(QStringLiteral("\"quesail\"")));

    const QString pb = autoDecodeMqPayload(buildSampleProtobuf(), QStringLiteral("auto"), &detected);
    QCOMPARE(detected, QStringLiteral("protobuf"));
    QVERIFY(pb.contains(QStringLiteral("hello")));

    const QString hex = autoDecodeMqPayload(QByteArray("\x01\x02\x03", 3), QStringLiteral("hex"), &detected);
    QCOMPARE(detected, QStringLiteral("hex"));
    QVERIFY(hex.contains(QStringLiteral("01 02 03")));
}

void MqDeepWorkbenchTest::mqttTopicTreeHierarchy() {
    QVector<MqttSampleMessage> msgs;
    msgs.append(MqttSampleMessage{QStringLiteral("sensors/room1/temp"), QByteArrayLiteral("22.5"), 1, false, 1000});
    msgs.append(MqttSampleMessage{QStringLiteral("sensors/room1/temp"), QByteArrayLiteral("23.0"), 1, true, 2000});
    msgs.append(MqttSampleMessage{QStringLiteral("sensors/room2/humidity"), QByteArrayLiteral("60"), 0, false, 1500});

    const MqttTopicTreeNode root = buildMqttTopicTree(msgs);
    QCOMPARE(root.messageCount, 3);
    QCOMPARE(root.children.size(), 1);
    QCOMPARE(root.children.at(0).segment, QStringLiteral("sensors"));
    QCOMPARE(root.children.at(0).messageCount, 3);
    QCOMPARE(root.children.at(0).children.size(), 2);

    const MqttTopicTreeNode &room1 = root.children.at(0).children.at(0);
    QCOMPARE(room1.segment, QStringLiteral("room1"));
    QCOMPARE(room1.messageCount, 2);
    const MqttTopicTreeNode &temp = room1.children.at(0);
    QCOMPARE(temp.fullTopic, QStringLiteral("sensors/room1/temp"));
    QCOMPARE(temp.lastPayload, QByteArrayLiteral("23.0"));
    QVERIFY(temp.lastRetained);

    const QStringList paths = listMqttTreeTopics(root);
    QCOMPARE(paths.size(), 2);
    QVERIFY(paths.contains(QStringLiteral("sensors/room1/temp")));
    QVERIFY(paths.contains(QStringLiteral("sensors/room2/humidity")));
}

void MqDeepWorkbenchTest::rabbitMqTopologyAndDlqBuilders() {
    RabbitMqTopologyRequest req;
    req.vhost = QStringLiteral("/");
    req.resource = QStringLiteral("bindings");
    const MqValidatedCommand topo = buildRabbitMqTopologyCommand(req);
    QVERIFY(topo.valid);
    QVERIFY(!topo.writes);
    QCOMPARE(topo.httpMethod, QStringLiteral("GET"));
    QVERIFY(topo.httpPath.contains("/api/bindings/"));

    req.resource = QStringLiteral("invalid");
    QVERIFY(!buildRabbitMqTopologyCommand(req).valid);

    RabbitMqDlqReplaySpec replay;
    replay.dlqName = QStringLiteral("orders.dlq");
    replay.targetExchange = QStringLiteral("amq.direct");
    replay.targetRoutingKey = QStringLiteral("orders");
    replay.count = 5;
    QVERIFY(!buildRabbitMqDlqReplayCommand(true, replay).valid);
    const MqValidatedCommand okReplay = buildRabbitMqDlqReplayCommand(false, replay);
    QVERIFY(okReplay.valid);
    QVERIFY(okReplay.writes);
    QVERIFY(!okReplay.warning.isEmpty());
    QVERIFY(okReplay.httpPath.contains("orders.dlq"));
}

void MqDeepWorkbenchTest::rocketMqDlqAndTraceBuilders() {
    RocketMqDlqSpec dlq;
    dlq.consumerGroup = QStringLiteral("billing-group");
    dlq.count = 10;
    dlq.replay = false;
    const MqValidatedCommand inspect = buildRocketMqDlqCommand(true, dlq);
    QVERIFY(inspect.valid);
    QCOMPARE(inspect.command.value(QStringLiteral("topic")).toString(), QStringLiteral("%DLQ%billing-group"));

    dlq.replay = true;
    QVERIFY(!buildRocketMqDlqCommand(true, dlq).valid);
    QVERIFY(buildRocketMqDlqCommand(false, dlq).valid);

    RocketMqTraceSpec trace;
    trace.topic = QStringLiteral("orders");
    QVERIFY(!buildRocketMqTraceCommand(trace).valid);
    trace.msgId = QStringLiteral("ABC123");
    const MqValidatedCommand traceCmd = buildRocketMqTraceCommand(trace);
    QVERIFY(traceCmd.valid);
    QCOMPARE(traceCmd.command.value(QStringLiteral("op")).toString(), QStringLiteral("trace"));
}

void MqDeepWorkbenchTest::natsStreamConfigBuilder() {
    NatsStreamConfigSpec spec;
    spec.stream = QStringLiteral("ORDERS");
    spec.subjects = QStringList{QStringLiteral("orders.>")};
    spec.retention = QStringLiteral("workqueue");
    spec.storage = QStringLiteral("file");
    spec.maxAgeSeconds = 3600;
    QVERIFY(!buildNatsStreamConfigCommand(true, spec).valid);

    const MqValidatedCommand streamCmd = buildNatsStreamConfigCommand(false, spec);
    QVERIFY(streamCmd.valid);
    QVERIFY(streamCmd.writes);
    QCOMPARE(streamCmd.command.value(QStringLiteral("operation")).toString(), QStringLiteral("stream_config"));

    spec.updateConsumer = true;
    spec.consumerName = QStringLiteral("worker1");
    spec.ackPolicy = QStringLiteral("explicit");
    const MqValidatedCommand consumerCmd = buildNatsStreamConfigCommand(false, spec);
    QVERIFY(consumerCmd.valid);
    QCOMPARE(consumerCmd.command.value(QStringLiteral("operation")).toString(), QStringLiteral("consumer_config"));

    spec.ackPolicy = QStringLiteral("bogus");
    QVERIFY(!buildNatsStreamConfigCommand(false, spec).valid);
}

void MqDeepWorkbenchTest::cloudMqCommandBuilders() {
    const QVector<DatabaseKind> kinds{
        DatabaseKind::Pulsar, DatabaseKind::Artemis, DatabaseKind::Sqs,
        DatabaseKind::ServiceBus, DatabaseKind::PubSub
    };
    for (int i = 0; i < kinds.size(); ++i) {
        QVERIFY(isCloudMqKind(kinds.at(i)));

        CloudMqCommandRequest listReq;
        listReq.kind = kinds.at(i);
        listReq.action = QStringLiteral("list");
        listReq.resource = QStringLiteral("orders");
        const CloudMqCommandSpec listSpec = buildCloudMqCommandSpec(true, listReq);
        QVERIFY(listSpec.valid);
        QVERIFY(!listSpec.writes);
        QVERIFY(!listSpec.httpPath.isEmpty());
        QVERIFY(!listSpec.commandText.isEmpty());

        CloudMqCommandRequest dlqReq = listReq;
        dlqReq.action = QStringLiteral("dlq");
        QVERIFY(buildCloudMqCommandSpec(true, dlqReq).valid);

        CloudMqCommandRequest pubReq = listReq;
        pubReq.action = QStringLiteral("publish");
        pubReq.payload = QStringLiteral("{\"hello\":\"world\"}");
        QVERIFY(!buildCloudMqCommandSpec(true, pubReq).valid);
        const CloudMqCommandSpec pubSpec = buildCloudMqCommandSpec(false, pubReq);
        QVERIFY(pubSpec.valid);
        QVERIFY(pubSpec.writes);
    }
}

void MqDeepWorkbenchTest::mqttDebuggerDialogSmoke() {
    MqMqttDebuggerDialog dlg(false);
    auto *w = dlg.debuggerWidget();
    QVERIFY(w != nullptr);

    w->addSubscriptionFilter(QStringLiteral("sensors/+/temp"), 1);
    QCOMPARE(w->subscriptionCount(), 1);

    w->appendSampleMessage(MqttSampleMessage{QStringLiteral("sensors/a/temp"), QByteArrayLiteral("{\"v\":21}"), 1, false, 100});
    QCOMPARE(w->messageCount(), 1);

    w->setPaused(true);
    w->appendSampleMessage(MqttSampleMessage{QStringLiteral("sensors/b/temp"), QByteArrayLiteral("{\"v\":22}"), 0, false, 200});
    QCOMPARE(w->messageCount(), 1);

    w->clearMessages();
    QCOMPARE(w->messageCount(), 0);
}

void MqDeepWorkbenchTest::liveTailDialogRingBufferSmoke() {
    MqLiveTailDialog dlg(DatabaseKind::Kafka, QStringLiteral("events"));
    dlg.startListening();
    QVERIFY(dlg.isListening());
    dlg.pauseListening();
    QVERIFY(!dlg.isListening());

    for (int i = 0; i < 510; ++i) {
        MqLiveTailEntry entry;
        entry.timestampMs = 1000 + i;
        entry.source = QStringLiteral("events");
        entry.key = QString::number(i);
        entry.payload = QByteArrayLiteral("{\"seq\":") + QByteArray::number(i) + '}';
        dlg.ingestMessage(entry);
    }
    QCOMPARE(dlg.messageCount(), kMqLiveTailMaxMessages);

    dlg.clearMessages();
    QCOMPARE(dlg.messageCount(), 0);
}

void MqDeepWorkbenchTest::topologyDlqDialogSmoke() {
    MqTopologyDlqDialog rmq(DatabaseKind::RabbitMq, QStringLiteral("/"), QStringLiteral("orders.dlq"), false);
    QCOMPARE(rmq.activeTabIndex(), 0);
    QVERIFY(!rmq.currentCommandPreview().isEmpty());

    MqTopologyDlqDialog rk(DatabaseKind::RocketMq, QStringLiteral("/"), QStringLiteral("group-a"), false);
    QCOMPARE(rk.activeTabIndex(), 1);
    QVERIFY(rk.currentCommandPreview().contains(QStringLiteral("%DLQ%group-a")));

    MqTopologyDlqDialog nats(DatabaseKind::Nats, QStringLiteral("/"), QStringLiteral("ORDERS"), false);
    QCOMPARE(nats.activeTabIndex(), 2);
    QVERIFY(nats.currentCommandPreview().contains(QStringLiteral("ORDERS")));

    MqTopologyDlqDialog pulsar(DatabaseKind::Pulsar, QStringLiteral("/"), QStringLiteral("events"), true);
    QCOMPARE(pulsar.activeTabIndex(), 3);
    QVERIFY(!pulsar.currentCommandPreview().isEmpty());
}

QTEST_MAIN(MqDeepWorkbenchTest)
#include "mq_deep_workbench_test.moc"
