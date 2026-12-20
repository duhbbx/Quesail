// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QJsonObject>

namespace quesail {

struct RabbitMqMessageCommand {
    enum class Operation { Preview, Publish, Subscribe };
    Operation operation=Operation::Preview;
    QByteArray path;
    QJsonObject body;
    QString vhost, name, key;
    QByteArray streamOffset;
    int count=10, seconds=5;
};

bool rabbitMqStreamAvailable();
RabbitMqMessageCommand parseRabbitMqMessageCommand(bool readOnly,const QJsonObject&,QueryLimits);
struct RabbitMqAmqpProperties {
    QString contentType;
    QString contentEncoding;
    int deliveryMode = 1;
    QString expirationMs;
    int priority = 0;
    QString correlationId;
    QString replyTo;
    QString messageId;
    QJsonObject headers;
};
QJsonObject serializeRabbitMqAmqpProperties(const RabbitMqAmqpProperties& props);
RabbitMqAmqpProperties parseRabbitMqAmqpProperties(const QJsonObject& obj);

}
