// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/database_types.hpp"
#include "quesail/mq_payload_codec.hpp"

#include <QJsonObject>
#include <QVector>
#include <functional>

class QLabel;
class QSplitter;
class QTableWidget;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {
class Button;
class CheckBox;
class MultiLineInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

inline constexpr int kMqLiveTailMaxMessages = 500;

/// Reusable MQTT live topic tree, subscription filter manager, message stream,
/// payload codec inspector, and publish composer (with Will message config).
class MqMqttDebuggerWidget final : public QWidget {
    Q_OBJECT

public:
    using CommandCallback = std::function<void(const QJsonObject &command)>;

    explicit MqMqttDebuggerWidget(bool readOnly = false,
                                  CommandCallback commandCallback = {},
                                  QWidget *parent = nullptr);

    void appendSampleMessage(const quesail::MqttSampleMessage &msg);
    void clearMessages();
    void addSubscriptionFilter(const QString &filter, int qos = 0);
    int subscriptionCount() const;
    int messageCount() const;
    bool isPaused() const { return paused_; }
    void setPaused(bool paused);
    QJsonObject buildPublishCommand(QString *errorOut = nullptr) const;

private:
    void setupUi();
    void applyTheme();
    void populateDecoderCombo(quesail::ui::Select *combo);
    void rebuildTopicTree();
    void populateTreeNode(const quesail::MqttTopicTreeNode &node, QTreeWidgetItem *parentItem);
    void refreshStreamTable();
    void updateInspectorForRow(int row);
    void insertPublishTemplate(int index);
    void emitSubscribeCommand(const QString &filter, int qos);
    void emitPublishCommand();

    bool readOnly_ = false;
    bool paused_ = false;
    bool applyingTheme_ = false;
    CommandCallback commandCallback_;
    QVector<quesail::MqttSampleMessage> messages_;
    QVector<int> visibleMessageIndices_;

    // Subscription panel
    quesail::ui::TextInput *subFilterInput_ = nullptr;
    quesail::ui::Select *subQosSelect_ = nullptr;
    quesail::ui::Button *subAddBtn_ = nullptr;
    quesail::ui::Button *subRemoveBtn_ = nullptr;
    QTableWidget *subTable_ = nullptr;

    // Topic tree
    QTreeWidget *topicTree_ = nullptr;
    QLabel *treeCountLabel_ = nullptr;

    // Stream & decoder
    quesail::ui::Button *pauseBtn_ = nullptr;
    quesail::ui::Button *clearBtn_ = nullptr;
    quesail::ui::CheckBox *autoScrollCheck_ = nullptr;
    quesail::ui::TextInput *streamFilterInput_ = nullptr;
    quesail::ui::Select *decoderSelect_ = nullptr;
    QLabel *detectedFormatBadge_ = nullptr;
    QTableWidget *streamTable_ = nullptr;
    quesail::ui::MultiLineInput *inspectorEdit_ = nullptr;
    QLabel *inspectorMetaLabel_ = nullptr;

    // Publish composer & Will config
    quesail::ui::TextInput *pubTopicInput_ = nullptr;
    quesail::ui::Select *pubQosSelect_ = nullptr;
    quesail::ui::CheckBox *pubRetainCheck_ = nullptr;
    quesail::ui::Select *pubPayloadModeSelect_ = nullptr;
    quesail::ui::Select *pubTemplateSelect_ = nullptr;
    quesail::ui::MultiLineInput *pubPayloadEdit_ = nullptr;
    quesail::ui::TextInput *willTopicInput_ = nullptr;
    quesail::ui::TextInput *willPayloadInput_ = nullptr;
    quesail::ui::Select *willQosSelect_ = nullptr;
    quesail::ui::CheckBox *willRetainCheck_ = nullptr;
    quesail::ui::PushButton *pubSendBtn_ = nullptr;
    QLabel *pubStatusLabel_ = nullptr;
};

/// Modal or non-modal dialog wrapper around MqMqttDebuggerWidget.
class MqMqttDebuggerDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    explicit MqMqttDebuggerDialog(bool readOnly = false,
                                  MqMqttDebuggerWidget::CommandCallback commandCallback = {},
                                  QWidget *parent = nullptr);

    MqMqttDebuggerWidget *debuggerWidget() const { return widget_; }

private:
    MqMqttDebuggerWidget *widget_ = nullptr;
};

/// Live message record displayed in MqLiveTailDialog's bounded 500-message ring buffer.
struct MqLiveTailEntry {
    qint64 timestampMs = 0;
    QString source;
    QString key;
    QByteArray payload;
    QString headersText;
};

/// Configurable polling / stream live-tail dialog for Kafka, RabbitMQ, RocketMQ,
/// NATS, Pulsar, Artemis, SQS, Service Bus, and Pub/Sub.
class MqLiveTailDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    using PollCallback = std::function<void(const QString &target)>;

    explicit MqLiveTailDialog(quesail::DatabaseKind kind,
                              const QString &initialTarget = QString(),
                              PollCallback pollCallback = {},
                              QWidget *parent = nullptr);
    ~MqLiveTailDialog() override;

    void ingestMessage(const MqLiveTailEntry &entry);
    void clearMessages();
    void startListening();
    void pauseListening();
    bool isListening() const { return listening_; }
    int messageCount() const { return messages_.size(); }
    quesail::DatabaseKind driverKind() const { return kind_; }

private:
    void setupUi(const QString &initialTarget);
    void applyTheme();
    void refreshTable();
    void updateInspector();
    void updateControls();

    quesail::DatabaseKind kind_ = quesail::DatabaseKind::Kafka;
    PollCallback pollCallback_;
    QTimer *pollTimer_ = nullptr;
    bool listening_ = false;
    bool applyingTheme_ = false;
    QVector<MqLiveTailEntry> messages_;
    QVector<int> visibleIndices_;

    QLabel *protocolBadge_ = nullptr;
    quesail::ui::TextInput *targetInput_ = nullptr;
    quesail::ui::NumberInput *intervalSpin_ = nullptr;
    quesail::ui::Button *startBtn_ = nullptr;
    quesail::ui::Button *pauseBtn_ = nullptr;
    quesail::ui::Button *clearBtn_ = nullptr;
    quesail::ui::TextInput *filterInput_ = nullptr;
    quesail::ui::Select *decoderSelect_ = nullptr;
    quesail::ui::CheckBox *autoScrollCheck_ = nullptr;
    QLabel *bufferBadge_ = nullptr;
    QTableWidget *streamTable_ = nullptr;
    QLabel *inspectorFormatLabel_ = nullptr;
    QLabel *inspectorMetaLabel_ = nullptr;
    quesail::ui::MultiLineInput *inspectorBodyEdit_ = nullptr;
    QLabel *statusLabel_ = nullptr;
};
