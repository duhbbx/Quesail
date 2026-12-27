// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/database_types.hpp"
#include "quesail/mq_payload_codec.hpp"

#include <QJsonObject>
#include <QString>
#include <functional>

class QLabel;
class QPoint;
class QTabWidget;
class QTableWidget;
class QWidget;

namespace quesail::ui {
class Button;
class CheckBox;
class MultiLineInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

/// Multi-tab MQ topology, dead-letter queue (DLQ) replay, message trace,
/// JetStream config, and cloud/enterprise broker command workbench dialog.
class MqTopologyDlqDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    using ExecuteCallback = std::function<void(const QString &commandJsonText)>;

    explicit MqTopologyDlqDialog(quesail::DatabaseKind kind,
                                 const QString &vhost = QStringLiteral("/"),
                                 const QString &initialTarget = QString(),
                                 bool readOnly = false,
                                 ExecuteCallback executeCallback = {},
                                 QWidget *parent = nullptr);

    int activeTabIndex() const;
    QString currentCommandPreview() const;
    quesail::DatabaseKind driverKind() const { return kind_; }

private:
    void setupUi(const QString &vhost, const QString &initialTarget);
    QWidget *buildRabbitMqTab(const QString &vhost, const QString &initialTarget);
    QWidget *buildRocketMqTab(const QString &initialTarget);
    QWidget *buildNatsTab(const QString &initialTarget);
    QWidget *buildCloudMqTab(const QString &initialTarget);
    void applyTheme();

    void refreshRabbitMqTopologyPreview();
    void refreshRabbitMqDlqPreview();
    void refreshRocketMqDlqPreview();
    void refreshRocketMqTracePreview();
    void refreshNatsPreview();
    void refreshCloudMqPreview();
    void emitExecute(const QString &commandText, bool isWrite);
    void copyText(const QString &text, const QString &statusMsg);

    quesail::DatabaseKind kind_ = quesail::DatabaseKind::RabbitMq;
    bool readOnly_ = false;
    bool applyingTheme_ = false;
    ExecuteCallback executeCallback_;
    QString lastPreviewText_;

    QTabWidget *tabs_ = nullptr;
    QLabel *readOnlyBadge_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    // RabbitMQ tab
    quesail::ui::TextInput *rmqVhostInput_ = nullptr;
    quesail::ui::Select *rmqResourceSelect_ = nullptr;
    quesail::ui::TextInput *rmqFilterInput_ = nullptr;
    QTableWidget *rmqTopologyTable_ = nullptr;
    quesail::ui::TextInput *rmqDlqNameInput_ = nullptr;
    quesail::ui::TextInput *rmqTargetExchangeInput_ = nullptr;
    quesail::ui::TextInput *rmqTargetKeyInput_ = nullptr;
    quesail::ui::NumberInput *rmqReplayCountSpin_ = nullptr;
    quesail::ui::CheckBox *rmqRequeueCheck_ = nullptr;
    QLabel *rmqWarningLabel_ = nullptr;
    quesail::ui::MultiLineInput *rmqPreviewEdit_ = nullptr;

    // RocketMQ tab
    quesail::ui::TextInput *rkGroupInput_ = nullptr;
    quesail::ui::TextInput *rkBrokerInput_ = nullptr;
    quesail::ui::TextInput *rkTargetTopicInput_ = nullptr;
    quesail::ui::NumberInput *rkDlqCountSpin_ = nullptr;
    quesail::ui::CheckBox *rkReplayCheck_ = nullptr;
    quesail::ui::TextInput *rkTraceTopicInput_ = nullptr;
    quesail::ui::TextInput *rkTraceMsgIdInput_ = nullptr;
    quesail::ui::TextInput *rkTraceKeyInput_ = nullptr;
    quesail::ui::MultiLineInput *rkPreviewEdit_ = nullptr;

    // NATS JetStream tab
    quesail::ui::TextInput *natsStreamInput_ = nullptr;
    quesail::ui::TextInput *natsSubjectsInput_ = nullptr;
    quesail::ui::Select *natsRetentionSelect_ = nullptr;
    quesail::ui::Select *natsStorageSelect_ = nullptr;
    quesail::ui::Select *natsDiscardSelect_ = nullptr;
    quesail::ui::NumberInput *natsMaxAgeSpin_ = nullptr;
    quesail::ui::CheckBox *natsConsumerModeCheck_ = nullptr;
    quesail::ui::TextInput *natsConsumerNameInput_ = nullptr;
    quesail::ui::Select *natsAckPolicySelect_ = nullptr;
    quesail::ui::NumberInput *natsMaxDeliverSpin_ = nullptr;
    quesail::ui::NumberInput *natsAckWaitSpin_ = nullptr;
    quesail::ui::MultiLineInput *natsPreviewEdit_ = nullptr;

    // Cloud & Enterprise MQ tab
    quesail::ui::Select *cloudKindSelect_ = nullptr;
    quesail::ui::Select *cloudActionSelect_ = nullptr;
    quesail::ui::TextInput *cloudNamespaceInput_ = nullptr;
    quesail::ui::TextInput *cloudResourceInput_ = nullptr;
    quesail::ui::TextInput *cloudSubscriptionInput_ = nullptr;
    quesail::ui::NumberInput *cloudCountSpin_ = nullptr;
    quesail::ui::MultiLineInput *cloudPayloadInput_ = nullptr;
    QLabel *cloudEndpointLabel_ = nullptr;
    quesail::ui::MultiLineInput *cloudPreviewEdit_ = nullptr;
};

/// Shows a concise context menu launching Topology/DLQ, Live Tail, and MQTT Debugger dialogs.
/// Keeps MqWorkbenchPane integration minimal.
void openMqExtendedToolsMenu(QWidget *parent,
                             QWidget *anchorWidget,
                             quesail::DatabaseKind kind,
                             const QString &vhost,
                             const QString &currentTarget,
                             bool readOnly,
                             std::function<void(const QString &commandJsonText)> onExecuteDraft);
