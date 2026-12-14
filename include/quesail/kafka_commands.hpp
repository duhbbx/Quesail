#pragma once

#include "quesail/types.hpp"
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

}
