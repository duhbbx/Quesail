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

}
