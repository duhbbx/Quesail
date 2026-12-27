// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mq_mqtt_live_pane.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractItemView>
#include <QDateTime>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QScopeGuard>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <utility>

namespace {
using namespace quesail::ui;
using Icon = quesail::ui::QuickActionIcon;

constexpr int kMaxMqttStreamMessages = 500;

void populatePayloadDecoderSelect(Select *combo) {
    combo->addItem(quesail::trText(QStringLiteral("自动")), QStringLiteral("auto"));
    combo->addItem(quesail::trText(QStringLiteral("JSON")), QStringLiteral("json"));
    combo->addItem(quesail::trText(QStringLiteral("Protobuf 原始字段")), QStringLiteral("protobuf"));
    combo->addItem(quesail::trText(QStringLiteral("MsgPack")), QStringLiteral("msgpack"));
    combo->addItem(quesail::trText(QStringLiteral("Gzip 解压")), QStringLiteral("gzip"));
    combo->addItem(quesail::trText(QStringLiteral("Hex")), QStringLiteral("hex"));
}

QTableWidget *createStreamTable(const QStringList &headers, QWidget *parent) {
    auto *table = new QTableWidget(0, headers.size(), parent);
    QStringList translated;
    translated.reserve(headers.size());
    for (int i = 0; i < headers.size(); ++i)
        translated.append(quesail::trText(headers.at(i)));
    table->setHorizontalHeaderLabels(translated);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

QString formatShortTime(qint64 timestampMs) {
    if (timestampMs <= 0)
        return QStringLiteral("-");
    return QDateTime::fromMSecsSinceEpoch(timestampMs).toString(QStringLiteral("HH:mm:ss.zzz"));
}

QString singleLinePreview(const QByteArray &payload) {
    if (payload.isEmpty())
        return QStringLiteral("(empty)");
    const QByteArray slice = payload.left(96);
    QString text = QString::fromUtf8(slice).simplified();
    if (text.isEmpty())
        return QString::fromLatin1(slice.left(24).toHex(' '));
    return text;
}

QString protocolBadgeName(quesail::DatabaseKind kind) {
    const QString base = quesail::mqProtocolDisplayName(kind);
    if (!base.isEmpty())
        return base;
    switch (kind) {
    case quesail::DatabaseKind::Pulsar: return QStringLiteral("Pulsar");
    case quesail::DatabaseKind::Artemis: return QStringLiteral("Artemis");
    case quesail::DatabaseKind::Sqs: return QStringLiteral("SQS");
    case quesail::DatabaseKind::ServiceBus: return QStringLiteral("Service Bus");
    case quesail::DatabaseKind::PubSub: return QStringLiteral("Pub/Sub");
    case quesail::DatabaseKind::Mqtt: return QStringLiteral("MQTT");
    default: return QStringLiteral("MQ");
    }
}

} // namespace

// ---------------------------------------------------------------------------
// MqMqttDebuggerWidget
// ---------------------------------------------------------------------------

MqMqttDebuggerWidget::MqMqttDebuggerWidget(bool readOnly,
                                           CommandCallback commandCallback,
                                           QWidget *parent)
    : QWidget(parent),
      readOnly_(readOnly),
      commandCallback_(std::move(commandCallback)) {
    setObjectName(QStringLiteral("mqMqttDebuggerWidget"));
    setupUi();
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void MqMqttDebuggerWidget::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto *mainSplitter = new QSplitter(Qt::Horizontal, this);

    // Left pane: Subscriptions + Topic Tree
    auto *leftPanel = new QWidget(mainSplitter);
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(6);

    auto *subBox = new QGroupBox(quesail::trText(QStringLiteral("订阅过滤列表")), leftPanel);
    auto *subLayout = new QVBoxLayout(subBox);
    subLayout->setSpacing(6);

    auto *subInputRow = new QHBoxLayout;
    subFilterInput_ = new TextInput(subBox);
    subFilterInput_->setObjectName(QStringLiteral("mqttSubFilterInput"));
    subFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("例如 sensors/+/temperature 或 #")));
    subQosSelect_ = new Select(subBox);
    subQosSelect_->setObjectName(QStringLiteral("mqttSubQosSelect"));
    subQosSelect_->addItem(QStringLiteral("QoS 0"), 0);
    subQosSelect_->addItem(QStringLiteral("QoS 1"), 1);
    subQosSelect_->addItem(QStringLiteral("QoS 2"), 2);
    subAddBtn_ = new Button(quesail::trText(QStringLiteral("订阅")), QStringLiteral("mqttSubAddBtn"), Icon::Add, subBox);
    subRemoveBtn_ = new Button(quesail::trText(QStringLiteral("移除")), QStringLiteral("mqttSubRemoveBtn"), Icon::Remove, subBox);
    subInputRow->addWidget(subFilterInput_, 1);
    subInputRow->addWidget(subQosSelect_);
    subInputRow->addWidget(subAddBtn_);
    subInputRow->addWidget(subRemoveBtn_);
    subLayout->addLayout(subInputRow);

    subTable_ = createStreamTable(QStringList{QStringLiteral("Topic 过滤"), QStringLiteral("QoS")}, subBox);
    subTable_->setObjectName(QStringLiteral("mqttSubTable"));
    subTable_->setMaximumHeight(130);
    subLayout->addWidget(subTable_);
    leftLayout->addWidget(subBox);

    auto *treeHeader = new QHBoxLayout;
    auto *treeTitle = new QLabel(quesail::trText(QStringLiteral("实时 Topic 树")), leftPanel);
    quesail::ui::applyRelativeFont(treeTitle, 0, true);
    treeCountLabel_ = new QLabel(QStringLiteral("0"), leftPanel);
    treeCountLabel_->setProperty("i18nSkip", true);
    treeHeader->addWidget(treeTitle);
    treeHeader->addStretch(1);
    treeHeader->addWidget(treeCountLabel_);
    leftLayout->addLayout(treeHeader);

    topicTree_ = new QTreeWidget(leftPanel);
    topicTree_->setObjectName(QStringLiteral("mqttTopicTree"));
    topicTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("Topic")),
        quesail::trText(QStringLiteral("计数")),
        quesail::trText(QStringLiteral("最新值"))
    });
    topicTree_->setAlternatingRowColors(true);
    topicTree_->header()->setStretchLastSection(true);
    leftLayout->addWidget(topicTree_, 1);

    // Right pane: Stream + Inspector + Publish Composer
    auto *rightSplitter = new QSplitter(Qt::Vertical, mainSplitter);

    // Top-right: Live stream & decoder
    auto *streamPanel = new QWidget(rightSplitter);
    auto *streamLayout = new QVBoxLayout(streamPanel);
    streamLayout->setContentsMargins(0, 0, 0, 0);
    streamLayout->setSpacing(6);

    auto *streamBar = new QHBoxLayout;
    pauseBtn_ = new Button(quesail::trText(QStringLiteral("暂停")), QStringLiteral("mqttPauseBtn"), Icon::Pause, streamPanel);
    clearBtn_ = new Button(quesail::trText(QStringLiteral("清空")), QStringLiteral("mqttClearBtn"), Icon::Erase, streamPanel);
    autoScrollCheck_ = new CheckBox(quesail::trText(QStringLiteral("自动滚动")), streamPanel);
    autoScrollCheck_->setChecked(true);
    streamFilterInput_ = new TextInput(streamPanel);
    streamFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("按 Topic 或内容过滤")));
    decoderSelect_ = new Select(streamPanel);
    decoderSelect_->setObjectName(QStringLiteral("mqttDecoderSelect"));
    populatePayloadDecoderSelect(decoderSelect_);
    detectedFormatBadge_ = new QLabel(QStringLiteral("-"), streamPanel);
    detectedFormatBadge_->setObjectName(QStringLiteral("mqttDetectedBadge"));
    detectedFormatBadge_->setProperty("i18nSkip", true);
    streamBar->addWidget(pauseBtn_);
    streamBar->addWidget(clearBtn_);
    streamBar->addWidget(autoScrollCheck_);
    streamBar->addWidget(streamFilterInput_, 1);
    streamBar->addWidget(new QLabel(quesail::trText(QStringLiteral("解码")), streamPanel));
    streamBar->addWidget(decoderSelect_);
    streamBar->addWidget(detectedFormatBadge_);
    streamLayout->addLayout(streamBar);

    streamTable_ = createStreamTable(QStringList{
        QStringLiteral("时间"), QStringLiteral("Topic"), QStringLiteral("QoS"),
        QStringLiteral("保留"), QStringLiteral("预览")
    }, streamPanel);
    streamTable_->setObjectName(QStringLiteral("mqttStreamTable"));
    streamLayout->addWidget(streamTable_, 1);

    inspectorMetaLabel_ = new QLabel(quesail::trText(QStringLiteral("选择一条消息以查看解码内容")), streamPanel);
    inspectorMetaLabel_->setProperty("i18nSkip", true);
    streamLayout->addWidget(inspectorMetaLabel_);
    inspectorEdit_ = new MultiLineInput(streamPanel);
    inspectorEdit_->setObjectName(QStringLiteral("mqttInspectorEdit"));
    inspectorEdit_->setReadOnly(true);
    inspectorEdit_->setMinimumHeight(110);
    streamLayout->addWidget(inspectorEdit_);

    // Bottom-right: Publish & Will Composer
    auto *pubBox = new QGroupBox(quesail::trText(QStringLiteral("发布消息与遗嘱配置")), rightSplitter);
    auto *pubLayout = new QVBoxLayout(pubBox);
    pubLayout->setSpacing(6);

    auto *pubRow = new QHBoxLayout;
    pubTopicInput_ = new TextInput(pubBox);
    pubTopicInput_->setObjectName(QStringLiteral("mqttPubTopicInput"));
    pubTopicInput_->setPlaceholderText(quesail::trText(QStringLiteral("发布 Topic，例如 devices/demo/cmd")));
    pubQosSelect_ = new Select(pubBox);
    pubQosSelect_->addItem(QStringLiteral("QoS 0"), 0);
    pubQosSelect_->addItem(QStringLiteral("QoS 1"), 1);
    pubQosSelect_->addItem(QStringLiteral("QoS 2"), 2);
    pubRetainCheck_ = new CheckBox(quesail::trText(QStringLiteral("Retain")), pubBox);
    pubPayloadModeSelect_ = new Select(pubBox);
    pubPayloadModeSelect_->addItem(QStringLiteral("JSON"), QStringLiteral("json"));
    pubPayloadModeSelect_->addItem(QStringLiteral("Hex"), QStringLiteral("hex"));
    pubTemplateSelect_ = new Select(pubBox);
    pubTemplateSelect_->addItem(quesail::trText(QStringLiteral("快捷模板")), -1);
    pubTemplateSelect_->addItem(quesail::trText(QStringLiteral("设备心跳")), 0);
    pubTemplateSelect_->addItem(quesail::trText(QStringLiteral("告警事件")), 1);
    pubTemplateSelect_->addItem(quesail::trText(QStringLiteral("Hex 二进制示例")), 2);
    pubRow->addWidget(pubTopicInput_, 1);
    pubRow->addWidget(pubQosSelect_);
    pubRow->addWidget(pubRetainCheck_);
    pubRow->addWidget(pubPayloadModeSelect_);
    pubRow->addWidget(pubTemplateSelect_);
    pubLayout->addLayout(pubRow);

    pubPayloadEdit_ = new MultiLineInput(pubBox);
    pubPayloadEdit_->setObjectName(QStringLiteral("mqttPubPayloadEdit"));
    pubPayloadEdit_->setPlaceholderText(quesail::trText(QStringLiteral("输入 JSON 文本或空格分隔的十六进制字节")));
    pubPayloadEdit_->setMaximumHeight(90);
    pubLayout->addWidget(pubPayloadEdit_);

    auto *willRow = new QHBoxLayout;
    willRow->addWidget(new QLabel(quesail::trText(QStringLiteral("Will 遗嘱")), pubBox));
    willTopicInput_ = new TextInput(pubBox);
    willTopicInput_->setPlaceholderText(quesail::trText(QStringLiteral("Will Topic")));
    willPayloadInput_ = new TextInput(pubBox);
    willPayloadInput_->setPlaceholderText(quesail::trText(QStringLiteral("Will Payload")));
    willQosSelect_ = new Select(pubBox);
    willQosSelect_->addItem(QStringLiteral("QoS 0"), 0);
    willQosSelect_->addItem(QStringLiteral("QoS 1"), 1);
    willQosSelect_->addItem(QStringLiteral("QoS 2"), 2);
    willRetainCheck_ = new CheckBox(quesail::trText(QStringLiteral("Will Retain")), pubBox);
    willRow->addWidget(willTopicInput_, 1);
    willRow->addWidget(willPayloadInput_, 1);
    willRow->addWidget(willQosSelect_);
    willRow->addWidget(willRetainCheck_);
    pubLayout->addLayout(willRow);

    auto *pubActionRow = new QHBoxLayout;
    pubStatusLabel_ = new QLabel(readOnly_ ? quesail::trText(QStringLiteral("只读连接已禁用发布")) : quesail::trText(QStringLiteral("就绪")), pubBox);
    pubSendBtn_ = new PushButton(quesail::trText(QStringLiteral("发布消息")), pubBox);
    pubSendBtn_->setObjectName(QStringLiteral("mqttPubSendBtn"));
    pubSendBtn_->setEnabled(!readOnly_);
    pubActionRow->addWidget(pubStatusLabel_, 1);
    pubActionRow->addWidget(pubSendBtn_);
    pubLayout->addLayout(pubActionRow);

    mainSplitter->addWidget(leftPanel);
    mainSplitter->addWidget(rightSplitter);
    mainSplitter->setStretchFactor(0, 2);
    mainSplitter->setStretchFactor(1, 3);
    rightSplitter->setStretchFactor(0, 3);
    rightSplitter->setStretchFactor(1, 2);
    root->addWidget(mainSplitter, 1);

    // Connections
    connect(subAddBtn_, &QToolButton::clicked, this, [this] {
        const QString filter = subFilterInput_->text().trimmed();
        if (filter.isEmpty())
            return;
        const int qos = subQosSelect_->currentData().toInt();
        addSubscriptionFilter(filter, qos);
        emitSubscribeCommand(filter, qos);
        subFilterInput_->clear();
    });
    connect(subRemoveBtn_, &QToolButton::clicked, this, [this] {
        const int row = subTable_->currentRow();
        if (row >= 0)
            subTable_->removeRow(row);
    });
    connect(pauseBtn_, &QToolButton::clicked, this, [this] { setPaused(!paused_); });
    connect(clearBtn_, &QToolButton::clicked, this, &MqMqttDebuggerWidget::clearMessages);
    connect(streamFilterInput_, &QLineEdit::textChanged, this, &MqMqttDebuggerWidget::refreshStreamTable);
    connect(decoderSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        updateInspectorForRow(streamTable_->currentRow());
    });
    connect(streamTable_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) {
        updateInspectorForRow(row);
    });
    connect(topicTree_, &QTreeWidget::itemSelectionChanged, this, [this] {
        auto *item = topicTree_->currentItem();
        if (!item)
            return;
        const QString fullTopic = item->data(0, Qt::UserRole).toString();
        if (!fullTopic.isEmpty())
            streamFilterInput_->setText(fullTopic);
    });
    connect(pubTemplateSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const int tpl = pubTemplateSelect_->itemData(idx).toInt();
        if (tpl >= 0)
            insertPublishTemplate(tpl);
        pubTemplateSelect_->setCurrentIndex(0);
    });
    connect(pubSendBtn_, &QPushButton::clicked, this, &MqMqttDebuggerWidget::emitPublishCommand);
}

void MqMqttDebuggerWidget::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(
        QStringLiteral(
            "QLabel#mqttDetectedBadge { background:%1; color:%2; border:1px solid %3; border-radius:4px; padding:1px 6px; font-weight:600; }"
            "QGroupBox { border:1px solid %4; border-radius:6px; margin-top:8px; padding-top:8px; color:%5; }"
            "QGroupBox::title { subcontrol-origin:margin; left:8px; padding:0 4px; }")
            .arg(c.accentSoft, c.accentText, c.accentBorder, c.borderSubtle, c.textPrimary));
}

void MqMqttDebuggerWidget::populateDecoderCombo(Select *combo) {
    populatePayloadDecoderSelect(combo);
}

void MqMqttDebuggerWidget::addSubscriptionFilter(const QString &filter, int qos) {
    const QString cleaned = filter.trimmed();
    if (cleaned.isEmpty() || !subTable_)
        return;
    for (int r = 0; r < subTable_->rowCount(); ++r) {
        if (auto *item = subTable_->item(r, 0); item && item->text() == cleaned) {
            subTable_->setItem(r, 1, new QTableWidgetItem(QString::number(qBound(0, qos, 2))));
            return;
        }
    }
    const int row = subTable_->rowCount();
    subTable_->insertRow(row);
    subTable_->setItem(row, 0, new QTableWidgetItem(cleaned));
    subTable_->setItem(row, 1, new QTableWidgetItem(QString::number(qBound(0, qos, 2))));
}

int MqMqttDebuggerWidget::subscriptionCount() const {
    return subTable_ ? subTable_->rowCount() : 0;
}

int MqMqttDebuggerWidget::messageCount() const {
    return int(messages_.size());
}

void MqMqttDebuggerWidget::setPaused(bool paused) {
    paused_ = paused;
    if (pauseBtn_) {
        pauseBtn_->setText(paused_ ? quesail::trText(QStringLiteral("继续"))
                                   : quesail::trText(QStringLiteral("暂停")));
    }
}

void MqMqttDebuggerWidget::appendSampleMessage(const quesail::MqttSampleMessage &msg) {
    if (paused_)
        return;
    messages_.append(msg);
    if (int(messages_.size()) > kMaxMqttStreamMessages)
        messages_.removeFirst();
    rebuildTopicTree();
    refreshStreamTable();
}

void MqMqttDebuggerWidget::clearMessages() {
    messages_.clear();
    visibleMessageIndices_.clear();
    if (topicTree_)
        topicTree_->clear();
    if (treeCountLabel_)
        treeCountLabel_->setText(QStringLiteral("0"));
    if (streamTable_)
        streamTable_->setRowCount(0);
    if (inspectorEdit_)
        inspectorEdit_->clear();
    if (detectedFormatBadge_)
        detectedFormatBadge_->setText(QStringLiteral("-"));
}

void MqMqttDebuggerWidget::rebuildTopicTree() {
    if (!topicTree_)
        return;
    const quesail::MqttTopicTreeNode root = quesail::buildMqttTopicTree(messages_);
    topicTree_->clear();
    for (int i = 0; i < root.children.size(); ++i)
        populateTreeNode(root.children.at(i), nullptr);
    topicTree_->expandAll();
    if (treeCountLabel_)
        treeCountLabel_->setText(QString::number(root.messageCount));
}

void MqMqttDebuggerWidget::populateTreeNode(const quesail::MqttTopicTreeNode &node,
                                            QTreeWidgetItem *parentItem) {
    QTreeWidgetItem *item = parentItem
        ? new QTreeWidgetItem(parentItem)
        : new QTreeWidgetItem(topicTree_);
    item->setText(0, node.segment);
    item->setText(1, QString::number(node.messageCount));
    item->setText(2, node.hasDirectMessage ? singleLinePreview(node.lastPayload) : QString());
    item->setData(0, Qt::UserRole, node.fullTopic);
    for (int i = 0; i < node.children.size(); ++i)
        populateTreeNode(node.children.at(i), item);
}

void MqMqttDebuggerWidget::refreshStreamTable() {
    if (!streamTable_)
        return;
    const QString filter = streamFilterInput_ ? streamFilterInput_->text().trimmed() : QString();
    streamTable_->setRowCount(0);
    visibleMessageIndices_.clear();
    for (int i = 0; i < messages_.size(); ++i) {
        const auto &msg = messages_.at(i);
        const QString preview = singleLinePreview(msg.payload);
        if (!filter.isEmpty() &&
            !msg.topic.contains(filter, Qt::CaseInsensitive) &&
            !preview.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        visibleMessageIndices_.append(i);
        const int r = streamTable_->rowCount();
        streamTable_->insertRow(r);
        streamTable_->setItem(r, 0, new QTableWidgetItem(formatShortTime(msg.timestampMs)));
        streamTable_->setItem(r, 1, new QTableWidgetItem(msg.topic));
        streamTable_->setItem(r, 2, new QTableWidgetItem(QString::number(msg.qos)));
        streamTable_->setItem(r, 3, new QTableWidgetItem(msg.retained ? QStringLiteral("Y") : QStringLiteral("N")));
        streamTable_->setItem(r, 4, new QTableWidgetItem(preview));
    }
    if (autoScrollCheck_ && autoScrollCheck_->isChecked() && streamTable_->rowCount() > 0)
        streamTable_->scrollToBottom();
}

void MqMqttDebuggerWidget::updateInspectorForRow(int row) {
    if (!inspectorEdit_ || row < 0 || row >= visibleMessageIndices_.size())
        return;
    const int idx = visibleMessageIndices_.at(row);
    if (idx < 0 || idx >= messages_.size())
        return;
    const auto &msg = messages_.at(idx);
    const QString mode = decoderSelect_ ? decoderSelect_->currentData().toString() : QStringLiteral("auto");
    QString detected;
    const QString decoded = quesail::autoDecodeMqPayload(msg.payload, mode, &detected);
    if (detectedFormatBadge_)
        detectedFormatBadge_->setText(detected.toUpper());
    if (inspectorMetaLabel_) {
        inspectorMetaLabel_->setText(
            quesail::trText(QStringLiteral("Topic: %1  |  QoS %2  |  %3 字节"))
                .arg(msg.topic)
                .arg(msg.qos)
                .arg(msg.payload.size()));
    }
    inspectorEdit_->setPlainText(decoded);
}

void MqMqttDebuggerWidget::insertPublishTemplate(int index) {
    if (!pubPayloadEdit_)
        return;
    switch (index) {
    case 0:
        if (pubTopicInput_ && pubTopicInput_->text().trimmed().isEmpty())
            pubTopicInput_->setText(QStringLiteral("devices/sensor-01/heartbeat"));
        if (pubPayloadModeSelect_)
            pubPayloadModeSelect_->setCurrentIndex(0);
        pubPayloadEdit_->setPlainText(QStringLiteral("{\"deviceId\":\"sensor-01\",\"status\":\"online\",\"battery\":96}"));
        break;
    case 1:
        if (pubTopicInput_ && pubTopicInput_->text().trimmed().isEmpty())
            pubTopicInput_->setText(QStringLiteral("alerts/temperature/high"));
        if (pubPayloadModeSelect_)
            pubPayloadModeSelect_->setCurrentIndex(0);
        pubPayloadEdit_->setPlainText(QStringLiteral("{\"level\":\"warning\",\"metric\":\"temp_c\",\"value\":82.5}"));
        break;
    case 2:
        if (pubTopicInput_ && pubTopicInput_->text().trimmed().isEmpty())
            pubTopicInput_->setText(QStringLiteral("devices/proto/frame"));
        if (pubPayloadModeSelect_)
            pubPayloadModeSelect_->setCurrentIndex(1);
        pubPayloadEdit_->setPlainText(QStringLiteral("08 96 01 12 05 68 65 6c 6c 6f"));
        break;
    default:
        break;
    }
}

QJsonObject MqMqttDebuggerWidget::buildPublishCommand(QString *errorOut) const {
    if (errorOut)
        errorOut->clear();
    const QString topic = pubTopicInput_ ? pubTopicInput_->text().trimmed() : QString();
    if (topic.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请输入发布 Topic。"));
        return QJsonObject{};
    }
    const QString rawPayload = pubPayloadEdit_ ? pubPayloadEdit_->toPlainText() : QString();
    const QString mode = pubPayloadModeSelect_ ? pubPayloadModeSelect_->currentData().toString() : QStringLiteral("json");
    QString payloadOut = rawPayload;
    if (mode == QLatin1String("hex")) {
        QByteArray cleaned = rawPayload.toLatin1();
        cleaned.replace(' ', "");
        cleaned.replace('\n', "");
        cleaned.replace('\r', "");
        cleaned.replace('\t', "");
        payloadOut = QString::fromLatin1(cleaned);
    }

    QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("publish")},
        {QStringLiteral("topic"), topic},
        {QStringLiteral("qos"), pubQosSelect_ ? pubQosSelect_->currentData().toInt() : 0},
        {QStringLiteral("retain"), pubRetainCheck_ && pubRetainCheck_->isChecked()},
        {QStringLiteral("encoding"), mode},
        {QStringLiteral("payload"), payloadOut}
    };
    const QString willTopic = willTopicInput_ ? willTopicInput_->text().trimmed() : QString();
    if (!willTopic.isEmpty()) {
        cmd.insert(QStringLiteral("will"), QJsonObject{
            {QStringLiteral("topic"), willTopic},
            {QStringLiteral("payload"), willPayloadInput_ ? willPayloadInput_->text() : QString()},
            {QStringLiteral("qos"), willQosSelect_ ? willQosSelect_->currentData().toInt() : 0},
            {QStringLiteral("retain"), willRetainCheck_ && willRetainCheck_->isChecked()}
        });
    }
    return cmd;
}

void MqMqttDebuggerWidget::emitSubscribeCommand(const QString &filter, int qos) {
    if (!commandCallback_)
        return;
    commandCallback_(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("subscribe")},
        {QStringLiteral("topic"), filter},
        {QStringLiteral("qos"), qBound(0, qos, 2)}
    });
}

void MqMqttDebuggerWidget::emitPublishCommand() {
    if (readOnly_)
        return;
    QString err;
    const QJsonObject cmd = buildPublishCommand(&err);
    if (!err.isEmpty()) {
        if (pubStatusLabel_)
            pubStatusLabel_->setText(err);
        return;
    }
    if (commandCallback_)
        commandCallback_(cmd);
    if (pubStatusLabel_) {
        pubStatusLabel_->setText(quesail::trText(QStringLiteral("已生成发布命令：%1"))
                                     .arg(cmd.value(QStringLiteral("topic")).toString()));
    }
}

// ---------------------------------------------------------------------------
// MqMqttDebuggerDialog
// ---------------------------------------------------------------------------

MqMqttDebuggerDialog::MqMqttDebuggerDialog(bool readOnly,
                                           MqMqttDebuggerWidget::CommandCallback commandCallback,
                                           QWidget *parent)
    : Dialog(parent) {
    setObjectName(QStringLiteral("mqMqttDebuggerDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("MQTT 实时主题树与调试器")));
    resize(1060, 700);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    widget_ = new MqMqttDebuggerWidget(readOnly, std::move(commandCallback), this);
    layout->addWidget(widget_);
}

// ---------------------------------------------------------------------------
// MqLiveTailDialog
// ---------------------------------------------------------------------------

MqLiveTailDialog::MqLiveTailDialog(quesail::DatabaseKind kind,
                                   const QString &initialTarget,
                                   PollCallback pollCallback,
                                   QWidget *parent)
    : Dialog(parent),
      kind_(kind),
      pollCallback_(std::move(pollCallback)) {
    setObjectName(QStringLiteral("mqLiveTailDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("MQ 实时消息流监听")));
    resize(980, 620);

    pollTimer_ = new QTimer(this);
    connect(pollTimer_, &QTimer::timeout, this, [this] {
        if (listening_ && pollCallback_)
            pollCallback_(targetInput_ ? targetInput_->text().trimmed() : QString());
    });

    setupUi(initialTarget);
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    updateControls();
}

MqLiveTailDialog::~MqLiveTailDialog() {
    if (pollTimer_)
        pollTimer_->stop();
}

void MqLiveTailDialog::setupUi(const QString &initialTarget) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *topBar = new QHBoxLayout;
    protocolBadge_ = new QLabel(protocolBadgeName(kind_), this);
    protocolBadge_->setObjectName(QStringLiteral("liveTailProtocolBadge"));
    protocolBadge_->setProperty("i18nSkip", true);
    topBar->addWidget(protocolBadge_);

    targetInput_ = new TextInput(initialTarget, this);
    targetInput_->setObjectName(QStringLiteral("liveTailTargetInput"));
    targetInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入 Topic / 队列 / 订阅名")));
    topBar->addWidget(targetInput_, 1);

    topBar->addWidget(new QLabel(quesail::trText(QStringLiteral("间隔")), this));
    intervalSpin_ = new NumberInput(this);
    intervalSpin_->setRange(1, 60);
    intervalSpin_->setValue(2);
    intervalSpin_->setSuffix(quesail::trText(QStringLiteral(" 秒")));
    topBar->addWidget(intervalSpin_);

    startBtn_ = new Button(quesail::trText(QStringLiteral("开始监听")), QStringLiteral("liveTailStartBtn"), Icon::Run, this);
    pauseBtn_ = new Button(quesail::trText(QStringLiteral("暂停")), QStringLiteral("liveTailPauseBtn"), Icon::Pause, this);
    clearBtn_ = new Button(quesail::trText(QStringLiteral("清空")), QStringLiteral("liveTailClearBtn"), Icon::Erase, this);
    topBar->addWidget(startBtn_);
    topBar->addWidget(pauseBtn_);
    topBar->addWidget(clearBtn_);
    root->addLayout(topBar);

    auto *filterBar = new QHBoxLayout;
    filterInput_ = new TextInput(this);
    filterInput_->setObjectName(QStringLiteral("liveTailFilterInput"));
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("按来源、Key 或消息内容过滤")));
    autoScrollCheck_ = new CheckBox(quesail::trText(QStringLiteral("自动滚动")), this);
    autoScrollCheck_->setChecked(true);
    decoderSelect_ = new Select(this);
    decoderSelect_->setObjectName(QStringLiteral("liveTailDecoderSelect"));
    populatePayloadDecoderSelect(decoderSelect_);
    bufferBadge_ = new QLabel(QStringLiteral("0 / 500"), this);
    bufferBadge_->setObjectName(QStringLiteral("liveTailBufferBadge"));
    bufferBadge_->setProperty("i18nSkip", true);
    filterBar->addWidget(filterInput_, 1);
    filterBar->addWidget(autoScrollCheck_);
    filterBar->addWidget(new QLabel(quesail::trText(QStringLiteral("解码")), this));
    filterBar->addWidget(decoderSelect_);
    filterBar->addWidget(bufferBadge_);
    root->addLayout(filterBar);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    streamTable_ = createStreamTable(QStringList{
        QStringLiteral("时间"), QStringLiteral("来源"), QStringLiteral("Key"), QStringLiteral("预览")
    }, splitter);
    streamTable_->setObjectName(QStringLiteral("liveTailStreamTable"));

    auto *inspectorPanel = new QWidget(splitter);
    auto *inspectorLayout = new QVBoxLayout(inspectorPanel);
    inspectorLayout->setContentsMargins(6, 0, 0, 0);
    inspectorLayout->setSpacing(6);
    auto *inspHeader = new QHBoxLayout;
    auto *inspTitle = new QLabel(quesail::trText(QStringLiteral("载荷详情")), inspectorPanel);
    quesail::ui::applyRelativeFont(inspTitle, 0, true);
    inspectorFormatLabel_ = new QLabel(QStringLiteral("-"), inspectorPanel);
    inspectorFormatLabel_->setObjectName(QStringLiteral("liveTailFormatBadge"));
    inspectorFormatLabel_->setProperty("i18nSkip", true);
    inspHeader->addWidget(inspTitle);
    inspHeader->addStretch(1);
    inspHeader->addWidget(inspectorFormatLabel_);
    inspectorLayout->addLayout(inspHeader);

    inspectorMetaLabel_ = new QLabel(QStringLiteral("-"), inspectorPanel);
    inspectorMetaLabel_->setProperty("i18nSkip", true);
    inspectorLayout->addWidget(inspectorMetaLabel_);

    inspectorBodyEdit_ = new MultiLineInput(inspectorPanel);
    inspectorBodyEdit_->setObjectName(QStringLiteral("liveTailInspectorEdit"));
    inspectorBodyEdit_->setReadOnly(true);
    inspectorLayout->addWidget(inspectorBodyEdit_, 1);

    splitter->addWidget(streamTable_);
    splitter->addWidget(inspectorPanel);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪（环形缓冲区上限 500 条）")), this);
    root->addWidget(statusLabel_);

    connect(startBtn_, &QToolButton::clicked, this, &MqLiveTailDialog::startListening);
    connect(pauseBtn_, &QToolButton::clicked, this, &MqLiveTailDialog::pauseListening);
    connect(clearBtn_, &QToolButton::clicked, this, &MqLiveTailDialog::clearMessages);
    connect(filterInput_, &QLineEdit::textChanged, this, &MqLiveTailDialog::refreshTable);
    connect(decoderSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        updateInspector();
    });
    connect(streamTable_, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) {
        updateInspector();
    });
    connect(intervalSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int seconds) {
        if (pollTimer_ && listening_)
            pollTimer_->setInterval(qMax(1, seconds) * 1000);
    });
}

void MqLiveTailDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(
        QStringLiteral(
            "QLabel#liveTailProtocolBadge, QLabel#liveTailFormatBadge { background:%1; color:%2; border:1px solid %3; border-radius:4px; padding:2px 8px; font-weight:600; }"
            "QLabel#liveTailBufferBadge { background:%4; color:%5; border:1px solid %6; border-radius:4px; padding:2px 8px; }")
            .arg(c.accentSoft, c.accentText, c.accentBorder, c.bgSubtle, c.textSecondary, c.borderSubtle));
}

void MqLiveTailDialog::startListening() {
    listening_ = true;
    const int sec = intervalSpin_ ? qMax(1, intervalSpin_->value()) : 2;
    if (pollTimer_)
        pollTimer_->start(sec * 1000);
    if (pollCallback_)
        pollCallback_(targetInput_ ? targetInput_->text().trimmed() : QString());
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("正在监听（每 %1 秒轮询）")).arg(sec));
    updateControls();
}

void MqLiveTailDialog::pauseListening() {
    listening_ = false;
    if (pollTimer_)
        pollTimer_->stop();
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已暂停监听")));
    updateControls();
}

void MqLiveTailDialog::ingestMessage(const MqLiveTailEntry &entry) {
    messages_.append(entry);
    while (int(messages_.size()) > kMqLiveTailMaxMessages)
        messages_.removeFirst();
    refreshTable();
}

void MqLiveTailDialog::clearMessages() {
    messages_.clear();
    visibleIndices_.clear();
    if (streamTable_)
        streamTable_->setRowCount(0);
    if (bufferBadge_)
        bufferBadge_->setText(QStringLiteral("0 / %1").arg(kMqLiveTailMaxMessages));
    if (inspectorBodyEdit_)
        inspectorBodyEdit_->clear();
    if (inspectorFormatLabel_)
        inspectorFormatLabel_->setText(QStringLiteral("-"));
    if (inspectorMetaLabel_)
        inspectorMetaLabel_->setText(QStringLiteral("-"));
}

void MqLiveTailDialog::refreshTable() {
    if (!streamTable_)
        return;
    const QString filter = filterInput_ ? filterInput_->text().trimmed() : QString();
    streamTable_->setRowCount(0);
    visibleIndices_.clear();
    for (int i = 0; i < messages_.size(); ++i) {
        const auto &m = messages_.at(i);
        const QString preview = singleLinePreview(m.payload);
        if (!filter.isEmpty() &&
            !m.source.contains(filter, Qt::CaseInsensitive) &&
            !m.key.contains(filter, Qt::CaseInsensitive) &&
            !preview.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        visibleIndices_.append(i);
        const int r = streamTable_->rowCount();
        streamTable_->insertRow(r);
        streamTable_->setItem(r, 0, new QTableWidgetItem(formatShortTime(m.timestampMs)));
        streamTable_->setItem(r, 1, new QTableWidgetItem(m.source));
        streamTable_->setItem(r, 2, new QTableWidgetItem(m.key));
        streamTable_->setItem(r, 3, new QTableWidgetItem(preview));
    }
    if (bufferBadge_) {
        bufferBadge_->setText(QStringLiteral("%1 / %2").arg(messages_.size()).arg(kMqLiveTailMaxMessages));
    }
    if (autoScrollCheck_ && autoScrollCheck_->isChecked() && streamTable_->rowCount() > 0)
        streamTable_->scrollToBottom();
}

void MqLiveTailDialog::updateInspector() {
    if (!streamTable_ || !inspectorBodyEdit_)
        return;
    const int row = streamTable_->currentRow();
    if (row < 0 || row >= visibleIndices_.size())
        return;
    const int idx = visibleIndices_.at(row);
    if (idx < 0 || idx >= messages_.size())
        return;
    const auto &entry = messages_.at(idx);
    const QString mode = decoderSelect_ ? decoderSelect_->currentData().toString() : QStringLiteral("auto");
    QString detected;
    const QString decoded = quesail::autoDecodeMqPayload(entry.payload, mode, &detected);
    if (inspectorFormatLabel_)
        inspectorFormatLabel_->setText(detected.toUpper());
    if (inspectorMetaLabel_) {
        inspectorMetaLabel_->setText(
            quesail::trText(QStringLiteral("来源: %1  |  Key: %2  |  %3 字节"))
                .arg(entry.source, entry.key.isEmpty() ? QStringLiteral("-") : entry.key)
                .arg(entry.payload.size()));
    }
    inspectorBodyEdit_->setPlainText(decoded);
}

void MqLiveTailDialog::updateControls() {
    if (startBtn_)
        startBtn_->setEnabled(!listening_);
    if (pauseBtn_)
        pauseBtn_->setEnabled(listening_);
}
