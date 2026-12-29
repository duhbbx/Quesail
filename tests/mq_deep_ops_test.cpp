// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mq_workbench_deep_ops.hpp"
#include "schema_payload_preview_widget.hpp"
#include "quesail/kafka_commands.hpp"
#include "quesail/mq_workbench.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTabWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

namespace {

ConnectionProfile makeKafkaProfile(bool readOnly = false) {
    ConnectionProfile p;
    p.id = QStringLiteral("kafka-deep-test");
    p.name = QStringLiteral("Kafka Deep Test");
    p.driver = DatabaseKind::Kafka;
    p.host = QStringLiteral("127.0.0.1");
    p.port = 19092;
    p.readOnly = readOnly;
    return p;
}

template <typename Fn>
bool throwsError(Fn &&fn) {
    try {
        fn();
        return false;
    } catch (const std::exception &) {
        return true;
    }
}

} // namespace

class MqDeepOpsTest final : public QObject {
    Q_OBJECT

private slots:
    void resetOffsetValidationAndReadOnly();
    void replayDlqValidationAndBounds();
    void schemaPayloadPreviewAttachment();
};

void MqDeepOpsTest::resetOffsetValidationAndReadOnly() {
    MqKafkaResetOffsetSpec spec;
    spec.group = QStringLiteral("orders-consumer");
    spec.topic = QStringLiteral("orders.events");
    spec.mode = KafkaResetOffsetMode::Earliest;
    spec.partition = -1;

    // Read-only connection must be blocked.
    const auto roCmd = buildKafkaResetOffsetCommand(true, spec);
    QVERIFY(!roCmd.valid);
    QVERIFY(!roCmd.error.isEmpty());

    // Earliest valid command.
    const auto earliestCmd = buildKafkaResetOffsetCommand(false, spec);
    QVERIFY(earliestCmd.valid);
    QVERIFY(earliestCmd.writes);
    QVERIFY(!earliestCmd.ephemeralReadOnly);
    QCOMPARE(earliestCmd.command.value(QStringLiteral("operation")).toString(), QStringLiteral("resetOffset"));
    QCOMPARE(earliestCmd.command.value(QStringLiteral("mode")).toString(), QStringLiteral("earliest"));
    QCOMPARE(earliestCmd.command.value(QStringLiteral("partition")).toInt(), -1);
    QCOMPARE(earliestCmd.command.value(QStringLiteral("confirm")).toString(), spec.group);

    // Parser agrees with builder on writable profile and rejects on read-only profile.
    const auto parsedEarliest = parseKafkaResetOffsetCommand(makeKafkaProfile(false), earliestCmd.commandText);
    QCOMPARE(parsedEarliest.group, spec.group);
    QCOMPARE(parsedEarliest.topic, spec.topic);
    QCOMPARE(parsedEarliest.mode, KafkaResetOffsetMode::Earliest);
    QCOMPARE(parsedEarliest.partition, -1);
    QVERIFY(throwsError([&] {
        (void)parseKafkaResetOffsetCommand(makeKafkaProfile(true), earliestCmd.commandText);
    }));

    // Empty group / invalid topic / invalid partition.
    {
        auto bad = spec;
        bad.group = QStringLiteral("   ");
        QVERIFY(!buildKafkaResetOffsetCommand(false, bad).valid);
    }
    {
        auto bad = spec;
        bad.topic = QStringLiteral("bad topic!");
        QVERIFY(!buildKafkaResetOffsetCommand(false, bad).valid);
    }
    {
        auto bad = spec;
        bad.partition = -2;
        QVERIFY(!buildKafkaResetOffsetCommand(false, bad).valid);
    }

    // Timestamp mode checks.
    {
        auto badTs = spec;
        badTs.mode = KafkaResetOffsetMode::Timestamp;
        badTs.timestampMs = -1;
        QVERIFY(!buildKafkaResetOffsetCommand(false, badTs).valid);

        auto okTs = badTs;
        okTs.timestampMs = 1700000000000;
        const auto tsCmd = buildKafkaResetOffsetCommand(false, okTs);
        QVERIFY(tsCmd.valid);
        QVERIFY(tsCmd.writes);
        const auto parsedTs = parseKafkaResetOffsetCommand(makeKafkaProfile(false), tsCmd.commandText);
        QCOMPARE(parsedTs.mode, KafkaResetOffsetMode::Timestamp);
        QCOMPARE(parsedTs.timestampMs, qint64(1700000000000));
    }

    // Offset mode checks.
    {
        auto badOff = spec;
        badOff.mode = KafkaResetOffsetMode::Offset;
        badOff.offset = -5;
        QVERIFY(!buildKafkaResetOffsetCommand(false, badOff).valid);

        auto okOff = badOff;
        okOff.offset = 42;
        okOff.partition = 2;
        const auto offCmd = buildKafkaResetOffsetCommand(false, okOff);
        QVERIFY(offCmd.valid);
        QVERIFY(offCmd.writes);
        const auto parsedOff = parseKafkaResetOffsetCommand(makeKafkaProfile(false), offCmd.commandText);
        QCOMPARE(parsedOff.mode, KafkaResetOffsetMode::Offset);
        QCOMPARE(parsedOff.offset, qint64(42));
        QCOMPARE(parsedOff.partition, 2);
    }

    // Missing confirm / invalid mode rejected by parser.
    QVERIFY(throwsError([&] {
        const QJsonObject noConfirm{
            {QStringLiteral("operation"), QStringLiteral("resetOffset")},
            {QStringLiteral("group"), QStringLiteral("g1")},
            {QStringLiteral("topic"), QStringLiteral("t1")},
            {QStringLiteral("mode"), QStringLiteral("latest")}
        };
        (void)parseKafkaResetOffsetCommand(makeKafkaProfile(false),
                                           QString::fromUtf8(QJsonDocument(noConfirm).toJson()));
    }));
    QVERIFY(throwsError([&] {
        const QJsonObject badMode{
            {QStringLiteral("operation"), QStringLiteral("resetOffset")},
            {QStringLiteral("group"), QStringLiteral("g1")},
            {QStringLiteral("topic"), QStringLiteral("t1")},
            {QStringLiteral("mode"), QStringLiteral("rewind")},
            {QStringLiteral("confirm"), QStringLiteral("g1")}
        };
        (void)parseKafkaResetOffsetCommand(makeKafkaProfile(false),
                                           QString::fromUtf8(QJsonDocument(badMode).toJson()));
    }));
}

void MqDeepOpsTest::replayDlqValidationAndBounds() {
    MqKafkaReplayDlqSpec spec;
    spec.sourceTopic = QStringLiteral("orders.dlq");
    spec.targetTopic = QStringLiteral("orders.events");
    spec.maxMessages = 100;
    spec.partition = -1;

    // Read-only rejection.
    QVERIFY(!buildKafkaReplayDlqCommand(true, spec).valid);

    // Same topic self-replay rejection.
    {
        auto same = spec;
        same.targetTopic = same.sourceTopic;
        QVERIFY(!buildKafkaReplayDlqCommand(false, same).valid);
    }

    // Boundary checks: maxMessages 0 and 501 rejected; 1 and 500 accepted.
    {
        auto zero = spec;
        zero.maxMessages = 0;
        QVERIFY(!buildKafkaReplayDlqCommand(false, zero).valid);

        auto over = spec;
        over.maxMessages = 501;
        QVERIFY(!buildKafkaReplayDlqCommand(false, over).valid);

        auto minOk = spec;
        minOk.maxMessages = 1;
        QVERIFY(buildKafkaReplayDlqCommand(false, minOk).valid);

        auto maxOk = spec;
        maxOk.maxMessages = 500;
        QVERIFY(buildKafkaReplayDlqCommand(false, maxOk).valid);
    }

    // Negative fromOffset and invalid partition rejected.
    {
        auto negFrom = spec;
        negFrom.fromOffset = qint64(-1);
        QVERIFY(!buildKafkaReplayDlqCommand(false, negFrom).valid);

        auto badPart = spec;
        badPart.partition = -2;
        QVERIFY(!buildKafkaReplayDlqCommand(false, badPart).valid);
    }

    // Valid command with fromOffset=0.
    spec.fromOffset = qint64(0);
    spec.partition = 1;
    const auto cmd = buildKafkaReplayDlqCommand(false, spec);
    QVERIFY(cmd.valid);
    QVERIFY(cmd.writes);
    QVERIFY(!cmd.ephemeralReadOnly);
    QCOMPARE(cmd.command.value(QStringLiteral("operation")).toString(), QStringLiteral("replayDlq"));
    QCOMPARE(cmd.command.value(QStringLiteral("sourceTopic")).toString(), spec.sourceTopic);
    QCOMPARE(cmd.command.value(QStringLiteral("targetTopic")).toString(), spec.targetTopic);
    QCOMPARE(cmd.command.value(QStringLiteral("maxMessages")).toInt(), 100);
    QCOMPARE(cmd.command.value(QStringLiteral("confirm")).toString(), spec.targetTopic);

    const auto parsed = parseKafkaReplayDlqCommand(makeKafkaProfile(false), cmd.commandText);
    QCOMPARE(parsed.sourceTopic, spec.sourceTopic);
    QCOMPARE(parsed.targetTopic, spec.targetTopic);
    QCOMPARE(parsed.maxMessages, 100);
    QCOMPARE(parsed.partition, 1);
    QVERIFY(parsed.fromOffset.has_value());
    QCOMPARE(*parsed.fromOffset, qint64(0));

    // Read-only parser rejection.
    QVERIFY(throwsError([&] {
        (void)parseKafkaReplayDlqCommand(makeKafkaProfile(true), cmd.commandText);
    }));
}

void MqDeepOpsTest::schemaPayloadPreviewAttachment() {
    QTabWidget tabs;
    auto *preview = quesail::ui::attachMqSchemaPayloadPreview(&tabs, &tabs);
    QVERIFY(preview != nullptr);
    QCOMPARE(tabs.count(), 1);

    MqMessageRecord rec;
    rec.bodyText = QStringLiteral("{\"orderId\":\"ORD-1\",\"ok\":true}");
    quesail::ui::updateMqSchemaPayloadPreview(preview, &rec);
    quesail::ui::updateMqSchemaPayloadPreview(preview, nullptr);
}

QTEST_MAIN(MqDeepOpsTest)
#include "mq_deep_ops_test.moc"
