// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QJsonObject>
#include <QPair>
#include <QVector>
#include <optional>

namespace quesail {

struct NatsMessageCommand {
    enum class Operation { Preview, Follow, Publish };
    Operation operation = Operation::Preview;
    QByteArray stream, subject, payload, messageId;
    quint64 sequence = 0;
    int count = 20, seconds = 5;
};

struct NatsStoredMessage {
    quint64 sequence=0;
    QByteArray subject, time, headers, body;
};

bool natsSubjectMatches(const QByteArray& pattern,const QByteArray& subject);
QByteArray natsMessageGetBody(quint64 sequence,const QByteArray& nextSubject);
std::optional<NatsStoredMessage> parseNatsStoredMessage(const QByteArray& response);
NatsMessageCommand parseNatsMessageCommand(bool readOnly,const QJsonObject&);
struct NatsPublishSpec {
    QString subject;
    QString replyTo;
    QByteArray payload;
    QVector<QPair<QString, QString>> headers;
    bool jetStream = false;
};
QByteArray formatNatsProtocolCommand(const NatsPublishSpec& spec);

}
