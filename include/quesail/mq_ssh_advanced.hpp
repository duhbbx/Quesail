// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

/// Node in a schema-less decoded Protobuf wire tree.
struct ProtobufFieldNode {
    int fieldNumber = 0;
    int wireType = 0;
    QString wireTypeName;
    QString decodedPreview;
    QVector<ProtobufFieldNode> children;
};

/// Decodes raw Protobuf wire bytes without a .proto schema, enforcing varint bounds and maxDepth.
QVector<ProtobufFieldNode> decodeProtobufWire(const QByteArray &data,
                                              int maxDepth = 4,
                                              QString *error = nullptr);

/// Formats a decoded Protobuf field tree as an indented human-readable text block.
QString formatProtobufTree(const QVector<ProtobufFieldNode> &nodes, int indent = 0);

/// Supported message broker families for MQ diagnostics and safe offset reset command generation.
enum class MqBrokerKind { Kafka, RocketMq, RabbitMq, Pulsar };

/// Validates inputs against shell injection and generates a safe CLI reset/inspection command preview
/// together with an explicit confirmation warning. Returns empty string if input validation fails.
QString buildMqSafeResetCommand(MqBrokerKind broker,
                                const QString &topicOrQueue,
                                const QString &consumerGroup,
                                const QString &timestampOrOffset,
                                QString *warningOut = nullptr);

/// Preset sysadmin diagnostic command entry for the SSH command palette.
struct SshCommandPreset {
    QString category;
    QString name;
    QString command;
    QString description;
};

/// Returns built-in sysadmin diagnostic presets (disk, network, processes, logs, Docker, DBs, ZMODEM).
QVector<SshCommandPreset> builtinSshCommandPalette();

/// Builds a validated argument list for server-to-server transfer (`scp -3`) without shell invocation.
/// Returns an empty list if any host, path, or port fails safety validation.
QStringList buildServerTransferPlan(const QString &srcHost,
                                    const QString &srcPath,
                                    const QString &dstHost,
                                    const QString &dstPath,
                                    int port = 22);

} // namespace quesail
