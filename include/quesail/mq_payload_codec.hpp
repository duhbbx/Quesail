// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/mq_workbench.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

inline constexpr int kMaxMqDecompressedBytes = 4 * 1024 * 1024; // 4 MiB safety bound
inline constexpr int kDefaultMqHexPreviewBytes = 4096;

/// Auto-detects Gzip (1f 8b) or Zlib (78 01 / 78 5e / 78 9c / 78 da) payloads
/// and decompresses them with a bounded maximum output of 4 MiB.
/// Sets formatOut to "gzip", "zlib", or empty string if input is not compressed.
QByteArray decompressMqPayload(const QByteArray &data,
                               QString *formatOut = nullptr,
                               bool *truncatedOut = nullptr,
                               QString *errorOut = nullptr);

/// Schema-less Protobuf wire-format decoder (varint, 64-bit, length-delimited
/// UTF-8 / nested message / raw bytes, 32-bit) returning formatted readable text.
QString decodeProtobufWirePreview(const QByteArray &data, int maxDepth = 4);

/// Compact bounds-checked MsgPack decoder (fixint, int/uint, fixmap/map, fixarray/array,
/// fixstr/str, bin, ext, bool, nil, float/double) returning formatted JSON-like text.
QString decodeMsgPackPreview(const QByteArray &data, QString *errorOut = nullptr);

/// Formats binary payload bytes as an offset + hex + ASCII dump bounded by maxBytes.
QString formatMqPayloadHex(const QByteArray &data, int maxBytes = kDefaultMqHexPreviewBytes);

/// Decodes a payload using preferredMode ("auto", "json", "protobuf", "msgpack", "gzip", "hex", "raw").
/// Sets detectedModeOut (if non-null) to the effective decoder mode used.
QString autoDecodeMqPayload(const QByteArray &data,
                            const QString &preferredMode = QStringLiteral("auto"),
                            QString *detectedModeOut = nullptr);

/// Sample MQTT message used for hierarchical topic tree aggregation.
struct MqttSampleMessage {
    QString topic;
    QByteArray payload;
    int qos = 0;
    bool retained = false;
    qint64 timestampMs = 0;
};

/// Hierarchical MQTT topic tree node built by splitting topic paths on '/'.
struct MqttTopicTreeNode {
    QString segment;
    QString fullTopic;
    bool hasDirectMessage = false;
    int messageCount = 0;
    QByteArray lastPayload;
    int lastQos = 0;
    bool lastRetained = false;
    qint64 lastTimestampMs = 0;
    QVector<MqttTopicTreeNode> children;
};

/// Builds a hierarchical topic tree with cumulative counts and latest message metadata.
MqttTopicTreeNode buildMqttTopicTree(const QVector<MqttSampleMessage> &messages);

/// Returns sorted full topic paths that have received at least one direct message.
QStringList listMqttTreeTopics(const MqttTopicTreeNode &root);

// ---------------------------------------------------------------------------
// Extended Topology, DLQ Replay, Trace, Stream Config, and Cloud MQ builders
// ---------------------------------------------------------------------------

struct RabbitMqTopologyRequest {
    QString vhost = QStringLiteral("/");
    QString resource = QStringLiteral("bindings"); // "exchanges", "queues", "bindings", "consumers"
    QString filterName;
};

struct RabbitMqDlqReplaySpec {
    QString vhost = QStringLiteral("/");
    QString dlqName;
    QString targetExchange = QStringLiteral("amq.default");
    QString targetRoutingKey;
    int count = 10;
    bool requeueOnError = true;
};

MqValidatedCommand buildRabbitMqTopologyCommand(const RabbitMqTopologyRequest &req);
MqValidatedCommand buildRabbitMqDlqReplayCommand(bool readOnly, const RabbitMqDlqReplaySpec &spec);

struct RocketMqDlqSpec {
    QString consumerGroup;
    QString broker;
    QString targetTopic;
    int count = 16;
    bool replay = false;
};

struct RocketMqTraceSpec {
    QString topic;
    QString msgId;
    QString key;
    int count = 32;
};

MqValidatedCommand buildRocketMqDlqCommand(bool readOnly, const RocketMqDlqSpec &spec);
MqValidatedCommand buildRocketMqTraceCommand(const RocketMqTraceSpec &spec);

struct NatsStreamConfigSpec {
    QString stream;
    QStringList subjects;
    QString retention = QStringLiteral("limits");   // "limits", "interest", "workqueue"
    QString storage = QStringLiteral("file");       // "file", "memory"
    QString discard = QStringLiteral("old");        // "old", "new"
    qint64 maxMsgs = -1;
    qint64 maxBytes = -1;
    qint64 maxAgeSeconds = 0;
    QString consumerName;
    QString ackPolicy = QStringLiteral("explicit"); // "explicit", "all", "none"
    int maxDeliver = -1;
    int ackWaitSeconds = 30;
    bool updateConsumer = false;
};

MqValidatedCommand buildNatsStreamConfigCommand(bool readOnly, const NatsStreamConfigSpec &spec);

struct CloudMqCommandRequest {
    DatabaseKind kind = DatabaseKind::Pulsar;
    QString action = QStringLiteral("list"); // "list", "inspect", "peek", "dlq", "publish", "replay"
    QString namespaceOrProject;
    QString resource;
    QString subscriptionOrGroup;
    QString routingKeyOrAddress;
    QString payload;
    int count = 10;
};

struct CloudMqCommandSpec {
    bool valid = false;
    bool writes = false;
    QString protocolName;
    QString operationSummary;
    QJsonObject commandJson;
    QString commandText;
    QString httpMethod;
    QByteArray httpPath;
    QString error;
};

/// Returns true for Pulsar, ActiveMQ Artemis, AWS SQS, Azure Service Bus, and Google Pub/Sub.
bool isCloudMqKind(DatabaseKind kind);

/// Builds validated management/inspection/DLQ/replay command specs for cloud & enterprise brokers.
CloudMqCommandSpec buildCloudMqCommandSpec(bool readOnly, const CloudMqCommandRequest &req);

} // namespace quesail
