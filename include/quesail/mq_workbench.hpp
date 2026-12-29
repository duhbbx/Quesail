// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

inline constexpr int kMaxMqMessages = 500;
inline constexpr int kMaxMqPublishBatch = 200;
inline constexpr int kMaxKafkaDlqReplayMessages = 500;
inline constexpr qint64 kDefaultMqLagWarningThreshold = 1000;

/// Returns true if the given DatabaseKind is supported by MqWorkbenchPane.
bool supportsMqWorkbench(DatabaseKind kind);

/// Returns a concise protocol display name for Kafka, RabbitMQ, RocketMQ, and NATS.
QString mqProtocolDisplayName(DatabaseKind kind);

enum class MqKafkaPreviewMode {
    Earliest,
    Offset,
    Latest,
    Timestamp
};

enum class RabbitMqAckMode {
    AckRequeueTrue,
    AckRequeueFalse,
    RejectRequeueTrue
};

QString rabbitMqAckModeKey(RabbitMqAckMode mode);
RabbitMqAckMode parseRabbitMqAckMode(const QString &key,
                                     RabbitMqAckMode fallback = RabbitMqAckMode::AckRequeueTrue);

enum class RocketMqMessageQueryMode {
    QueueOffset,
    ByKey,
    ByMsgId
};

struct MqValidatedCommand {
    bool valid = false;
    bool writes = false;
    bool ephemeralReadOnly = false;
    QJsonObject command;
    QString commandText;
    QString httpMethod;
    QByteArray httpPath;
    QJsonObject httpBody;
    QString error;
    QString warning;
};

// ---------------------------------------------------------------------------
// Kafka command builders
// ---------------------------------------------------------------------------

struct MqKafkaPreviewSpec {
    QString topic;
    int partition = 0;
    MqKafkaPreviewMode mode = MqKafkaPreviewMode::Earliest;
    qint64 offset = 0;
    int seconds = 5;
    QString key;
    std::optional<qint64> startUtcMs;
    std::optional<qint64> endUtcMs;
};

struct MqKafkaPublishSpec {
    QString topic;
    int partition = -1;
    QString key;
    QString headersJson;
    QString payload;
};

struct MqKafkaCreateTopicSpec {
    QString topic;
    int partitions = 1;
    int replicationFactor = 1;
    QString configsText;
};

enum class KafkaResetOffsetMode;

struct MqKafkaResetOffsetSpec {
    QString group;
    QString topic;
    KafkaResetOffsetMode mode = static_cast<KafkaResetOffsetMode>(0);
    qint64 timestampMs = -1;
    qint64 offset = -1;
    int partition = -1;
};

struct MqKafkaReplayDlqSpec {
    QString sourceTopic;
    QString targetTopic;
    int maxMessages = 50;
    int partition = -1;
    std::optional<qint64> fromOffset;
};

MqValidatedCommand buildKafkaStatusCommand();
MqValidatedCommand buildKafkaTopicsCommand();
MqValidatedCommand buildKafkaPartitionsCommand(const QString &topic);
MqValidatedCommand buildKafkaGroupsCommand();
MqValidatedCommand buildKafkaLagCommand(const QString &group);
MqValidatedCommand buildKafkaPreviewCommand(const MqKafkaPreviewSpec &spec);
MqValidatedCommand buildKafkaPublishCommand(bool readOnly, const MqKafkaPublishSpec &spec);
MqValidatedCommand buildKafkaCreateTopicCommand(bool readOnly, const MqKafkaCreateTopicSpec &spec);
MqValidatedCommand buildKafkaResetOffsetCommand(bool readOnly, const MqKafkaResetOffsetSpec &spec);
MqValidatedCommand buildKafkaReplayDlqCommand(bool readOnly, const MqKafkaReplayDlqSpec &spec);

// ---------------------------------------------------------------------------
// RabbitMQ Management HTTP API & QueryService command builders
// ---------------------------------------------------------------------------

struct MqRabbitMqPreviewSpec {
    QString vhost = QStringLiteral("/");
    QString queue;
    int count = 10;
    RabbitMqAckMode ackMode = RabbitMqAckMode::AckRequeueTrue;
    QString routingKey;
    int truncateBytes = 131072;
};

struct MqRabbitMqPublishSpec {
    QString vhost = QStringLiteral("/");
    QString exchange = QStringLiteral("amq.default");
    QString routingKey;
    QString headersJson;
    QString payload;
    bool persistent = true;
    QString contentType = QStringLiteral("application/json");
};

MqValidatedCommand buildRabbitMqOverviewCommand();
MqValidatedCommand buildRabbitMqVhostsCommand();
MqValidatedCommand buildRabbitMqExchangesCommand(const QString &vhost = QStringLiteral("/"));
MqValidatedCommand buildRabbitMqQueuesCommand(const QString &vhost = QStringLiteral("/"));
MqValidatedCommand buildRabbitMqBindingsCommand(const QString &vhost = QStringLiteral("/"));
MqValidatedCommand buildRabbitMqConsumersCommand(const QString &vhost = QStringLiteral("/"));
MqValidatedCommand buildRabbitMqPreviewCommand(bool readOnly, const MqRabbitMqPreviewSpec &spec);
MqValidatedCommand buildRabbitMqPublishCommand(bool readOnly, const MqRabbitMqPublishSpec &spec);

// ---------------------------------------------------------------------------
// RocketMQ command builders
// ---------------------------------------------------------------------------

struct MqRocketMqPreviewSpec {
    QString topic;
    QString broker;
    int queue = 0;
    RocketMqMessageQueryMode mode = RocketMqMessageQueryMode::QueueOffset;
    QString offsetOrEarliest = QStringLiteral("earliest");
    QString key;
    QString msgId;
    int count = 16;
};

struct MqRocketMqPublishSpec {
    QString topic;
    QString broker;
    int queue = 0;
    QString tag;
    QString key;
    QString payload;
};

MqValidatedCommand buildRocketMqStatusCommand();
MqValidatedCommand buildRocketMqTopicsCommand();
MqValidatedCommand buildRocketMqTopicQueuesCommand(const QString &topic);
MqValidatedCommand buildRocketMqGroupsCommand();
MqValidatedCommand buildRocketMqOffsetsCommand(const QString &topic, const QString &group = QString());
MqValidatedCommand buildRocketMqPreviewCommand(const MqRocketMqPreviewSpec &spec);
MqValidatedCommand buildRocketMqPublishCommand(bool readOnly, const MqRocketMqPublishSpec &spec);

// ---------------------------------------------------------------------------
// NATS & JetStream command builders
// ---------------------------------------------------------------------------

struct MqNatsPreviewSpec {
    QString stream;
    QString subject;
    quint64 sequence = 0;
    int count = 20;
};

struct MqNatsPublishSpec {
    QString stream;
    QString subject;
    QString messageId;
    QString headersJson;
    QString payload;
};

MqValidatedCommand buildNatsInfoCommand();
MqValidatedCommand buildNatsStreamsCommand(int offset = 0);
MqValidatedCommand buildNatsConsumersCommand(const QString &stream, int offset = 0);
MqValidatedCommand buildNatsConsumerInfoCommand(const QString &stream, const QString &consumer);
MqValidatedCommand buildNatsPreviewCommand(const MqNatsPreviewSpec &spec);
MqValidatedCommand buildNatsPublishCommand(bool readOnly, const MqNatsPublishSpec &spec);

// ---------------------------------------------------------------------------
// Bounded validation, response parsers, and JSON / lag helpers
// ---------------------------------------------------------------------------

bool validateMqBatchCount(int count, QString *error = nullptr);

/// Formats valid JSON objects/arrays with 2-space indentation; returns raw text if not JSON.
QString formatPrettyJsonOrRaw(const QString &raw, bool *isJson = nullptr);

struct MqNodeEntry {
    QString id;
    QString name;
    QString address;
    QString cluster;
    QString detail;
};

struct MqTopicQueueEntry {
    QString name;
    QString kind;
    QString scope;
    int partitionsOrQueues = 0;
    qint64 readyMessages = 0;
    qint64 unackedMessages = 0;
    int consumers = 0;
    QString state;
    double publishRate = 0.0;
    double deliverRate = 0.0;
    QString rawDetail;
};

struct MqConsumerGroupEntry {
    QString group;
    QString state;
    QString scope;
    int activeMembers = 0;
    int retryQueues = 0;
    bool consumeEnabled = true;
};

struct MqConsumerLagRow {
    QString group;
    QString topicOrQueue;
    int partitionOrQueueId = 0;
    QString leaderOrNode;
    qint64 committedOffset = -1;
    qint64 endOffset = -1;
    qint64 lag = 0;
    QString state;
    int activeMembers = 0;
};

struct MqLagSummary {
    qint64 totalLag = 0;
    qint64 maxLag = 0;
    int rowCount = 0;
    int highLagRows = 0;
    bool highLagWarning = false;
};

struct MqMessageRecord {
    int index = 0;
    QString partitionOrQueue;
    qint64 offsetOrSeq = 0;
    qint64 timestampMs = 0;
    QString timestampText;
    QString id;
    QString key;
    QString subjectOrRoutingKey;
    QString headersText;
    QJsonObject headersJson;
    QString bodyText;
    QString prettyBodyText;
    qint64 bodyBytes = 0;
    bool redelivered = false;
    QString encoding;
};

struct MqMessageParseResult {
    QVector<MqMessageRecord> messages;
    int totalInputRows = 0;
    bool truncated = false;
};

struct MqPayloadTemplate {
    QString name;
    QString description;
    QString headersJson;
    QString payloadJson;
};

QVector<MqNodeEntry> parseMqStatusResult(DatabaseKind kind, const QueryResult &result);
QVector<MqTopicQueueEntry> parseMqTopicsOrQueuesResult(DatabaseKind kind,
                                                       const QueryResult &result,
                                                       const QString &scope = QString());
QVector<MqConsumerGroupEntry> parseMqConsumerGroupsResult(DatabaseKind kind, const QueryResult &result);
QVector<MqConsumerLagRow> parseMqConsumerLagResult(DatabaseKind kind,
                                                 const QString &groupOrScope,
                                                 const QueryResult &result);
MqLagSummary summarizeMqLag(const QVector<MqConsumerLagRow> &rows,
                            qint64 warningThreshold = kDefaultMqLagWarningThreshold);

MqMessageParseResult parseMqMessagesResult(DatabaseKind kind,
                                           const QueryResult &result,
                                           int maxMessages = kMaxMqMessages);

QVector<MqMessageRecord> filterMqMessages(const QVector<MqMessageRecord> &messages,
                                          const QString &query,
                                          bool searchKey = true,
                                          bool searchHeaders = true,
                                          bool searchBody = true,
                                          bool caseSensitive = false);

QVector<MqPayloadTemplate> buildMqTemplatePayloads(DatabaseKind kind);

} // namespace quesail
