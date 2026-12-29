// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QJsonArray>
#include <QMap>

namespace quesail {

struct KafkaCommand {
    enum class Operation { Status, Topics, Partitions, Groups, Lag, Preview, Subscribe, Publish, CreateTopic };
    Operation operation = Operation::Status;
    QString topic, group;
    std::optional<QByteArray> key, value;
    int partition = -1;
    int partitions = 1;
    int replicationFactor = 1;
    QMap<QString, QString> configs;
    qint64 offset = 0;
    int seconds = 5;
    bool latest = false;
};

KafkaCommand parseKafkaCommand(const ConnectionProfile&, const QString&);
QString formatKafkaBrokerEndpoint(const QString &host, int port, int brokerId = -1);
QMap<QString, QString> parseAndValidateKafkaTopicConfigs(const QString &rawLines,
                                                         QString *error = nullptr);

struct KafkaTimeWindow {
    std::optional<qint64> startUtcMs;
    std::optional<qint64> endUtcMs;
};
bool validateKafkaTimeWindow(const KafkaTimeWindow &window, QString *error = nullptr);
bool kafkaTimestampInWindow(qint64 messageUtcMs, const KafkaTimeWindow &window);

struct KafkaMessageRecord {
    int partition = 0;
    qint64 offset = 0;
    qint64 timestampUtcMs = 0;
    QString key;
    QString value;
};
struct KafkaMessageFilterOptions {
    QString query;
    bool searchKey = true;
    bool searchValue = true;
    bool caseSensitive = false;
    int maxResults = 1000;
};
struct KafkaMessageFilterResult {
    QVector<KafkaMessageRecord> matches;
    bool truncated = false;
    int scannedCount = 0;
};
KafkaMessageFilterResult filterKafkaMessages(const QVector<KafkaMessageRecord> &messages,
                                             const KafkaMessageFilterOptions &options = {});

struct KafkaSocksProxySpec {
    QString host;
    int port = 1080;
    bool remoteDns = true;
    QString username;
};
struct KafkaSocksProxyResult {
    bool valid = false;
    QString proxyUrl;
    QMap<QString, QString> clientProperties;
    QString error;
};
KafkaSocksProxyResult buildKafkaSocksProxyConfig(const KafkaSocksProxySpec &spec);

QStringList normalizeKafkaBootstrapServers(const QString &rawBootstrapSpec,
                                         QString *error = nullptr);
struct KafkaTlsClientConfig {
    QString caCertPath;
    QString clientCertPath;
    QString clientKeyPath;
    bool verifyHostname = true;
};
QMap<QString, QString> buildKafkaSslClientProperties(const KafkaTlsClientConfig &cfg,
                                                     QString *error = nullptr);
QVector<KafkaMessageRecord> sortKafkaMessagesByTimestamp(const QVector<KafkaMessageRecord> &messages,
                                                         bool descending = true);
bool kafkaVersionUsesLegacyZookeeperDiscovery(const QString &brokerVersion);
struct KafkaAwsMskIamConfig {
    QString region;
    QString awsProfile;
    QString roleArn;
    QString securityProtocol = QStringLiteral("SASL_SSL");
    QString saslMechanism = QStringLiteral("AWS_MSK_IAM");
    bool valid = false;
    QString error;
};
KafkaAwsMskIamConfig buildKafkaAwsMskIamConfig(const QString &region,
                                               const QString &awsProfile = {},
                                               const QString &roleArn = {});
struct KafkaConsumerGroupTopicSummary {
    QString groupId;
    QString topic;
    qint64 totalLag = 0;
    int activeMembers = 0;
};
QVector<KafkaConsumerGroupTopicSummary> aggregateKafkaTopicConsumerGroups(
    const QJsonArray &groupsJson,
    const QString &topicFilter = {});
int clampKafkaBootstrapTimeoutMs(int requestedMs);

enum class KafkaResetOffsetMode {
    Earliest,
    Latest,
    Timestamp,
    Offset
};

QString kafkaResetOffsetModeKey(KafkaResetOffsetMode mode);
bool parseKafkaResetOffsetMode(const QString &key, KafkaResetOffsetMode &out);

struct KafkaResetOffsetCommand {
    QString group;
    QString topic;
    KafkaResetOffsetMode mode = KafkaResetOffsetMode::Earliest;
    qint64 timestampMs = -1;
    qint64 offset = -1;
    int partition = -1;
};

KafkaResetOffsetCommand parseKafkaResetOffsetCommand(const ConnectionProfile &profile,
                                                     const QString &script);

struct KafkaReplayDlqCommand {
    QString sourceTopic;
    QString targetTopic;
    int maxMessages = 50;
    int partition = -1;
    std::optional<qint64> fromOffset;
};

KafkaReplayDlqCommand parseKafkaReplayDlqCommand(const ConnectionProfile &profile,
                                                 const QString &script);

}
