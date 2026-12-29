// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/mq_workbench.hpp"

#include <QString>
#include <functional>

class QTabWidget;
class QWidget;

namespace quesail::ui {

class SchemaPayloadPreviewWidget;

/// Embeds a Schema/Protobuf/Avro/MessagePack payload decoder tab into the
/// message detail inspector area of MqWorkbenchPane.
SchemaPayloadPreviewWidget *attachMqSchemaPayloadPreview(QTabWidget *inspectorTabs,
                                                         QWidget *parent);

/// Feeds a selected message record's raw bytes into the embedded schema decoder.
void updateMqSchemaPayloadPreview(SchemaPayloadPreviewWidget *widget,
                                  const quesail::MqMessageRecord *record);

/// Shows the Kafka topic creation dialog and returns the validated command.
quesail::MqValidatedCommand showKafkaCreateTopicDialog(QWidget *parent,
                                                       bool readOnly,
                                                       QString *createdTopicOut = nullptr);

/// Shows the Kafka consumer-group offset safe reset dialog with explicit
/// danger warning and group-name confirmation.
quesail::MqValidatedCommand showKafkaResetOffsetDialog(QWidget *parent,
                                                       bool readOnly,
                                                       const QString &initialGroup = QString(),
                                                       const QString &initialTopic = QString(),
                                                       int initialPartition = -1);

/// Shows the Kafka dead-letter queue (DLQ) replay dialog with bounded message
/// count (1..500) and explicit target-topic confirmation.
quesail::MqValidatedCommand showKafkaReplayDlqDialog(QWidget *parent,
                                                     bool readOnly,
                                                     const QString &initialSourceTopic = QString(),
                                                     const QString &initialTargetTopic = QString());

/// Convenience launcher bridging non-Kafka brokers (RabbitMQ/RocketMQ/NATS/Cloud)
/// directly into MqTopologyDlqDialog with an execute callback.
void openBrokerTopologyDlqDialog(QWidget *parent,
                                 quesail::DatabaseKind kind,
                                 const QString &vhost,
                                 const QString &target,
                                 bool readOnly,
                                 std::function<void(const QString &commandJsonText)> onExecute);

/// Shows a deep troubleshooting menu:
/// - Kafka: Reset Offset, Replay DLQ, plus Topology/DLQ extended tools
/// - Non-Kafka: directly opens MqTopologyDlqDialog or extended tools menu
void openMqDeepOpsMenu(QWidget *parent,
                       QWidget *anchorWidget,
                       quesail::DatabaseKind kind,
                       const QString &vhost,
                       const QString &currentGroup,
                       const QString &currentTarget,
                       bool readOnly,
                       std::function<void(const QString &commandJsonText)> onExecuteDraft);

} // namespace quesail::ui
