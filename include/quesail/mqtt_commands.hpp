// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QJsonObject>
#include <QStringList>

namespace quesail {

struct MqttCommand {
    enum class Operation { Info, Topics, Subscribe, Publish };
    Operation operation=Operation::Info;
    QByteArray topic, payload;
    int count=20, seconds=5;
    bool retainedOnly=false, retain=false;
};

struct MqttPublication {
    QByteArray topic, payload;
    quint16 id=0;
    bool duplicate=false, retained=false;
};

MqttCommand parseMqttCommand(bool readOnly,const QJsonObject&);
bool mqttTopicMatches(const QByteArray& filter,const QByteArray& topic);
QByteArray mqttPacket(quint8 header,const QByteArray& body);
QByteArray mqttField(const QByteArray&);
MqttPublication parseMqttPublication(quint8 header,const QByteArray&);
QStringList loadSavedMqttTopics(const QString &profileId);
void saveMqttTopics(const QString &profileId, const QStringList &topics);
bool addSavedMqttTopic(const QString &profileId, const QString &topicFilter);
bool removeSavedMqttTopic(const QString &profileId, const QString &topicFilter);

}
