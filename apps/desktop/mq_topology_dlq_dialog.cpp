// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mq_topology_dlq_dialog.hpp"
#include "mq_mqtt_live_pane.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QScopeGuard>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>
#include <utility>

namespace {
using namespace quesail::ui;
using Icon = quesail::ui::QuickActionIcon;

constexpr int kTabRabbitMq = 0;
constexpr int kTabRocketMq = 1;
constexpr int kTabNats = 2;
constexpr int kTabCloudMq = 3;

int defaultTabForKind(quesail::DatabaseKind kind) {
    if (kind == quesail::DatabaseKind::RabbitMq)
        return kTabRabbitMq;
    if (kind == quesail::DatabaseKind::RocketMq)
        return kTabRocketMq;
    if (kind == quesail::DatabaseKind::Nats)
        return kTabNats;
    if (quesail::isCloudMqKind(kind))
        return kTabCloudMq;
    return kTabRabbitMq;
}

QTableWidget *makeSimpleTable(const QStringList &headers, QWidget *parent) {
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

} // namespace

MqTopologyDlqDialog::MqTopologyDlqDialog(quesail::DatabaseKind kind,
                                         const QString &vhost,
                                         const QString &initialTarget,
                                         bool readOnly,
                                         ExecuteCallback executeCallback,
                                         QWidget *parent)
    : Dialog(parent),
      kind_(kind),
      readOnly_(readOnly),
      executeCallback_(std::move(executeCallback)) {
    setObjectName(QStringLiteral("mqTopologyDlqDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("MQ 拓扑、死信重放与云消息队列管理")));
    resize(980, 680);

    setupUi(vhost, initialTarget);
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();

    refreshRabbitMqTopologyPreview();
    refreshRocketMqDlqPreview();
    refreshNatsPreview();
    refreshCloudMqPreview();
}

void MqTopologyDlqDialog::setupUi(const QString &vhost, const QString &initialTarget) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *header = new QHBoxLayout;
    auto *title = new QLabel(quesail::trText(QStringLiteral("拓扑结构、死信重放与高级配置")), this);
    quesail::ui::applyRelativeFont(title, 1, true);
    header->addWidget(title);
    header->addStretch(1);

    readOnlyBadge_ = new QLabel(quesail::trText(QStringLiteral("只读模式")), this);
    readOnlyBadge_->setObjectName(QStringLiteral("mqTopoReadOnlyBadge"));
    header->addWidget(readOnlyBadge_);
    readOnlyBadge_->setVisible(readOnly_);
    root->addLayout(header);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("mqTopologyTabs"));
    tabs_->addTab(buildRabbitMqTab(vhost, initialTarget), QStringLiteral("RabbitMQ"));
    tabs_->addTab(buildRocketMqTab(initialTarget), QStringLiteral("RocketMQ"));
    tabs_->addTab(buildNatsTab(initialTarget), QStringLiteral("NATS JetStream"));
    tabs_->addTab(buildCloudMqTab(initialTarget), quesail::trText(QStringLiteral("云与企业 MQ")));
    tabs_->setCurrentIndex(defaultTabForKind(kind_));
    root->addWidget(tabs_, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("mqTopoStatusLabel"));
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(closeBtn);
    root->addLayout(footer);
}

QWidget *MqTopologyDlqDialog::buildRabbitMqTab(const QString &vhost, const QString &initialTarget) {
    auto *page = new QWidget(tabs_);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *topoBox = new QGroupBox(quesail::trText(QStringLiteral("Exchanges / Queues / Bindings 拓扑")), page);
    auto *topoLayout = new QVBoxLayout(topoBox);
    auto *filterRow = new QHBoxLayout;
    rmqVhostInput_ = new TextInput(vhost.trimmed().isEmpty() ? QStringLiteral("/") : vhost.trimmed(), topoBox);
    rmqVhostInput_->setMaximumWidth(120);
    rmqResourceSelect_ = new Select(topoBox);
    rmqResourceSelect_->addItem(quesail::trText(QStringLiteral("Bindings 绑定")), QStringLiteral("bindings"));
    rmqResourceSelect_->addItem(quesail::trText(QStringLiteral("Exchanges 交换机")), QStringLiteral("exchanges"));
    rmqResourceSelect_->addItem(quesail::trText(QStringLiteral("Queues 队列")), QStringLiteral("queues"));
    rmqResourceSelect_->addItem(quesail::trText(QStringLiteral("Consumers 消费者")), QStringLiteral("consumers"));
    rmqFilterInput_ = new TextInput(topoBox);
    rmqFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("按名称过滤（可选）")));
    auto *topoPreviewBtn = new Button(quesail::trText(QStringLiteral("生成查询")), QStringLiteral("rmqTopoPreviewBtn"), Icon::Search, topoBox);
    auto *topoRunBtn = new Button(quesail::trText(QStringLiteral("发送至查询页")), QStringLiteral("rmqTopoRunBtn"), Icon::Query, topoBox);
    filterRow->addWidget(new QLabel(QStringLiteral("vhost"), topoBox));
    filterRow->addWidget(rmqVhostInput_);
    filterRow->addWidget(rmqResourceSelect_);
    filterRow->addWidget(rmqFilterInput_, 1);
    filterRow->addWidget(topoPreviewBtn);
    filterRow->addWidget(topoRunBtn);
    topoLayout->addLayout(filterRow);

    rmqTopologyTable_ = makeSimpleTable(QStringList{
        QStringLiteral("源 / Exchange"), QStringLiteral("目标 / Queue"),
        QStringLiteral("Routing Key"), QStringLiteral("类型 / 状态")
    }, topoBox);
    rmqTopologyTable_->setMaximumHeight(130);
    topoLayout->addWidget(rmqTopologyTable_);
    layout->addWidget(topoBox);

    auto *dlqBox = new QGroupBox(quesail::trText(QStringLiteral("死信队列检查与重放 (DLQ Replay)")), page);
    auto *dlqLayout = new QVBoxLayout(dlqBox);
    auto *form = new QFormLayout;
    rmqDlqNameInput_ = new TextInput(initialTarget.isEmpty() ? QStringLiteral("orders.dlq") : initialTarget, dlqBox);
    rmqTargetExchangeInput_ = new TextInput(QStringLiteral("amq.default"), dlqBox);
    rmqTargetKeyInput_ = new TextInput(QStringLiteral("orders"), dlqBox);
    rmqReplayCountSpin_ = new NumberInput(dlqBox);
    rmqReplayCountSpin_->setRange(1, quesail::kMaxMqPublishBatch);
    rmqReplayCountSpin_->setValue(10);
    rmqRequeueCheck_ = new CheckBox(quesail::trText(QStringLiteral("投递失败时保留/重回队列")), dlqBox);
    rmqRequeueCheck_->setChecked(true);
    form->addRow(quesail::trText(QStringLiteral("死信队列名")), rmqDlqNameInput_);
    form->addRow(quesail::trText(QStringLiteral("目标 Exchange")), rmqTargetExchangeInput_);
    form->addRow(quesail::trText(QStringLiteral("目标 Routing Key")), rmqTargetKeyInput_);
    form->addRow(quesail::trText(QStringLiteral("重放条数上限")), rmqReplayCountSpin_);
    form->addRow(QString(), rmqRequeueCheck_);
    dlqLayout->addLayout(form);

    rmqWarningLabel_ = new QLabel(QString(), dlqBox);
    rmqWarningLabel_->setObjectName(QStringLiteral("mqTopoWarningLabel"));
    rmqWarningLabel_->setWordWrap(true);
    dlqLayout->addWidget(rmqWarningLabel_);

    auto *btnRow = new QHBoxLayout;
    auto *dlqPreviewBtn = new Button(quesail::trText(QStringLiteral("预览重放命令")), QStringLiteral("rmqDlqPreviewBtn"), Icon::Debug, dlqBox);
    auto *dlqCopyBtn = new Button(quesail::trText(QStringLiteral("复制命令")), QStringLiteral("rmqDlqCopyBtn"), Icon::Copy, dlqBox);
    auto *dlqExecBtn = new PushButton(quesail::trText(QStringLiteral("执行重放")), dlqBox);
    dlqExecBtn->setEnabled(!readOnly_);
    btnRow->addWidget(dlqPreviewBtn);
    btnRow->addWidget(dlqCopyBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(dlqExecBtn);
    dlqLayout->addLayout(btnRow);
    layout->addWidget(dlqBox);

    rmqPreviewEdit_ = new MultiLineInput(page);
    rmqPreviewEdit_->setObjectName(QStringLiteral("rmqPreviewEdit"));
    rmqPreviewEdit_->setReadOnly(true);
    layout->addWidget(rmqPreviewEdit_, 1);

    connect(topoPreviewBtn, &QToolButton::clicked, this, &MqTopologyDlqDialog::refreshRabbitMqTopologyPreview);
    connect(rmqResourceSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        refreshRabbitMqTopologyPreview();
    });
    connect(topoRunBtn, &QToolButton::clicked, this, [this] {
        refreshRabbitMqTopologyPreview();
        emitExecute(rmqPreviewEdit_->toPlainText(), false);
    });
    connect(dlqPreviewBtn, &QToolButton::clicked, this, &MqTopologyDlqDialog::refreshRabbitMqDlqPreview);
    connect(dlqCopyBtn, &QToolButton::clicked, this, [this] {
        copyText(rmqPreviewEdit_->toPlainText(), quesail::trText(QStringLiteral("已复制 RabbitMQ 命令")));
    });
    connect(dlqExecBtn, &QPushButton::clicked, this, [this] {
        refreshRabbitMqDlqPreview();
        emitExecute(rmqPreviewEdit_->toPlainText(), true);
    });
    return page;
}

QWidget *MqTopologyDlqDialog::buildRocketMqTab(const QString &initialTarget) {
    auto *page = new QWidget(tabs_);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *dlqBox = new QGroupBox(quesail::trText(QStringLiteral("RocketMQ 死信 (%DLQ%) 检查与重放")), page);
    auto *dlqForm = new QFormLayout(dlqBox);
    rkGroupInput_ = new TextInput(initialTarget.isEmpty() ? QStringLiteral("order-consumer") : initialTarget, dlqBox);
    rkBrokerInput_ = new TextInput(dlqBox);
    rkBrokerInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选 Broker 名称")));
    rkTargetTopicInput_ = new TextInput(dlqBox);
    rkTargetTopicInput_->setPlaceholderText(quesail::trText(QStringLiteral("重投目标 Topic（可选）")));
    rkDlqCountSpin_ = new NumberInput(dlqBox);
    rkDlqCountSpin_->setRange(1, quesail::kMaxMqMessages);
    rkDlqCountSpin_->setValue(16);
    rkReplayCheck_ = new CheckBox(quesail::trText(QStringLiteral("生成重放命令（取消则仅只读检查）")), dlqBox);
    dlqForm->addRow(quesail::trText(QStringLiteral("消费组名")), rkGroupInput_);
    dlqForm->addRow(quesail::trText(QStringLiteral("Broker")), rkBrokerInput_);
    dlqForm->addRow(quesail::trText(QStringLiteral("重投目标")), rkTargetTopicInput_);
    dlqForm->addRow(quesail::trText(QStringLiteral("消息数量")), rkDlqCountSpin_);
    dlqForm->addRow(QString(), rkReplayCheck_);
    auto *dlqBtns = new QHBoxLayout;
    auto *rkDlqGenBtn = new Button(quesail::trText(QStringLiteral("生成死信命令")), QStringLiteral("rkDlqGenBtn"), Icon::Debug, dlqBox);
    auto *rkDlqRunBtn = new PushButton(quesail::trText(QStringLiteral("发送至查询页")), dlqBox);
    dlqBtns->addWidget(rkDlqGenBtn);
    dlqBtns->addStretch(1);
    dlqBtns->addWidget(rkDlqRunBtn);
    dlqForm->addRow(dlqBtns);
    layout->addWidget(dlqBox);

    auto *traceBox = new QGroupBox(quesail::trText(QStringLiteral("消息轨迹查询 (Message Trace)")), page);
    auto *traceForm = new QFormLayout(traceBox);
    rkTraceTopicInput_ = new TextInput(initialTarget.isEmpty() ? QStringLiteral("orders") : initialTarget, traceBox);
    rkTraceMsgIdInput_ = new TextInput(traceBox);
    rkTraceMsgIdInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入 MsgId")));
    rkTraceKeyInput_ = new TextInput(traceBox);
    rkTraceKeyInput_->setPlaceholderText(quesail::trText(QStringLiteral("或输入 Message Key")));
    traceForm->addRow(quesail::trText(QStringLiteral("Topic")), rkTraceTopicInput_);
    traceForm->addRow(QStringLiteral("MsgId"), rkTraceMsgIdInput_);
    traceForm->addRow(QStringLiteral("Key"), rkTraceKeyInput_);
    auto *traceBtns = new QHBoxLayout;
    auto *rkTraceBtn = new Button(quesail::trText(QStringLiteral("生成轨迹查询")), QStringLiteral("rkTraceBtn"), Icon::Search, traceBox);
    auto *rkCopyBtn = new Button(quesail::trText(QStringLiteral("复制命令")), QStringLiteral("rkCopyBtn"), Icon::Copy, traceBox);
    traceBtns->addWidget(rkTraceBtn);
    traceBtns->addWidget(rkCopyBtn);
    traceBtns->addStretch(1);
    traceForm->addRow(traceBtns);
    layout->addWidget(traceBox);

    rkPreviewEdit_ = new MultiLineInput(page);
    rkPreviewEdit_->setObjectName(QStringLiteral("rkPreviewEdit"));
    rkPreviewEdit_->setReadOnly(true);
    layout->addWidget(rkPreviewEdit_, 1);

    connect(rkDlqGenBtn, &QToolButton::clicked, this, &MqTopologyDlqDialog::refreshRocketMqDlqPreview);
    connect(rkDlqRunBtn, &QPushButton::clicked, this, [this] {
        refreshRocketMqDlqPreview();
        emitExecute(rkPreviewEdit_->toPlainText(), rkReplayCheck_ && rkReplayCheck_->isChecked());
    });
    connect(rkTraceBtn, &QToolButton::clicked, this, &MqTopologyDlqDialog::refreshRocketMqTracePreview);
    connect(rkCopyBtn, &QToolButton::clicked, this, [this] {
        copyText(rkPreviewEdit_->toPlainText(), quesail::trText(QStringLiteral("已复制 RocketMQ 命令")));
    });
    return page;
}

QWidget *MqTopologyDlqDialog::buildNatsTab(const QString &initialTarget) {
    auto *page = new QWidget(tabs_);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *form = new QFormLayout;
    natsStreamInput_ = new TextInput(initialTarget.isEmpty() ? QStringLiteral("ORDERS") : initialTarget, page);
    natsSubjectsInput_ = new TextInput(QStringLiteral("orders.>"), page);
    natsRetentionSelect_ = new Select(page);
    natsRetentionSelect_->addItem(QStringLiteral("limits"), QStringLiteral("limits"));
    natsRetentionSelect_->addItem(QStringLiteral("interest"), QStringLiteral("interest"));
    natsRetentionSelect_->addItem(QStringLiteral("workqueue"), QStringLiteral("workqueue"));
    natsStorageSelect_ = new Select(page);
    natsStorageSelect_->addItem(QStringLiteral("file"), QStringLiteral("file"));
    natsStorageSelect_->addItem(QStringLiteral("memory"), QStringLiteral("memory"));
    natsDiscardSelect_ = new Select(page);
    natsDiscardSelect_->addItem(QStringLiteral("old"), QStringLiteral("old"));
    natsDiscardSelect_->addItem(QStringLiteral("new"), QStringLiteral("new"));
    natsMaxAgeSpin_ = new NumberInput(page);
    natsMaxAgeSpin_->setRange(0, 86400 * 365);
    natsMaxAgeSpin_->setValue(86400);
    natsMaxAgeSpin_->setSuffix(quesail::trText(QStringLiteral(" 秒")));
    natsConsumerModeCheck_ = new CheckBox(quesail::trText(QStringLiteral("编辑 Consumer Ack 策略（而非 Stream）")), page);
    natsConsumerNameInput_ = new TextInput(QStringLiteral("worker"), page);
    natsAckPolicySelect_ = new Select(page);
    natsAckPolicySelect_->addItem(QStringLiteral("explicit"), QStringLiteral("explicit"));
    natsAckPolicySelect_->addItem(QStringLiteral("all"), QStringLiteral("all"));
    natsAckPolicySelect_->addItem(QStringLiteral("none"), QStringLiteral("none"));
    natsMaxDeliverSpin_ = new NumberInput(page);
    natsMaxDeliverSpin_->setRange(-1, 10000);
    natsMaxDeliverSpin_->setValue(5);
    natsAckWaitSpin_ = new NumberInput(page);
    natsAckWaitSpin_->setRange(1, 3600);
    natsAckWaitSpin_->setValue(30);
    natsAckWaitSpin_->setSuffix(quesail::trText(QStringLiteral(" 秒")));

    form->addRow(QStringLiteral("Stream"), natsStreamInput_);
    form->addRow(QStringLiteral("Subjects"), natsSubjectsInput_);
    form->addRow(QStringLiteral("Retention"), natsRetentionSelect_);
    form->addRow(QStringLiteral("Storage"), natsStorageSelect_);
    form->addRow(QStringLiteral("Discard"), natsDiscardSelect_);
    form->addRow(QStringLiteral("Max Age"), natsMaxAgeSpin_);
    form->addRow(QString(), natsConsumerModeCheck_);
    form->addRow(QStringLiteral("Consumer"), natsConsumerNameInput_);
    form->addRow(QStringLiteral("Ack Policy"), natsAckPolicySelect_);
    form->addRow(QStringLiteral("Max Deliver"), natsMaxDeliverSpin_);
    form->addRow(QStringLiteral("Ack Wait"), natsAckWaitSpin_);
    layout->addLayout(form);

    auto *btns = new QHBoxLayout;
    auto *genBtn = new Button(quesail::trText(QStringLiteral("生成配置命令")), QStringLiteral("natsGenBtn"), Icon::Format, page);
    auto *copyBtn = new Button(quesail::trText(QStringLiteral("复制命令")), QStringLiteral("natsCopyBtn"), Icon::Copy, page);
    auto *applyBtn = new PushButton(quesail::trText(QStringLiteral("发送至查询页")), page);
    applyBtn->setEnabled(!readOnly_);
    btns->addWidget(genBtn);
    btns->addWidget(copyBtn);
    btns->addStretch(1);
    btns->addWidget(applyBtn);
    layout->addLayout(btns);

    natsPreviewEdit_ = new MultiLineInput(page);
    natsPreviewEdit_->setObjectName(QStringLiteral("natsPreviewEdit"));
    natsPreviewEdit_->setReadOnly(true);
    layout->addWidget(natsPreviewEdit_, 1);

    connect(genBtn, &QToolButton::clicked, this, &MqTopologyDlqDialog::refreshNatsPreview);
    connect(copyBtn, &QToolButton::clicked, this, [this] {
        copyText(natsPreviewEdit_->toPlainText(), quesail::trText(QStringLiteral("已复制 NATS 配置命令")));
    });
    connect(applyBtn, &QPushButton::clicked, this, [this] {
        refreshNatsPreview();
        emitExecute(natsPreviewEdit_->toPlainText(), true);
    });
    return page;
}

QWidget *MqTopologyDlqDialog::buildCloudMqTab(const QString &initialTarget) {
    auto *page = new QWidget(tabs_);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *form = new QFormLayout;
    cloudKindSelect_ = new Select(page);
    cloudKindSelect_->addItem(QStringLiteral("Apache Pulsar"), int(quesail::DatabaseKind::Pulsar));
    cloudKindSelect_->addItem(QStringLiteral("ActiveMQ Artemis"), int(quesail::DatabaseKind::Artemis));
    cloudKindSelect_->addItem(QStringLiteral("Amazon SQS"), int(quesail::DatabaseKind::Sqs));
    cloudKindSelect_->addItem(QStringLiteral("Azure Service Bus"), int(quesail::DatabaseKind::ServiceBus));
    cloudKindSelect_->addItem(QStringLiteral("Google Cloud Pub/Sub"), int(quesail::DatabaseKind::PubSub));
    if (quesail::isCloudMqKind(kind_)) {
        const int idx = cloudKindSelect_->findData(int(kind_));
        if (idx >= 0)
            cloudKindSelect_->setCurrentIndex(idx);
    }

    cloudActionSelect_ = new Select(page);
    cloudActionSelect_->addItem(quesail::trText(QStringLiteral("列出资源 (List)")), QStringLiteral("list"));
    cloudActionSelect_->addItem(quesail::trText(QStringLiteral("查看详情 (Inspect)")), QStringLiteral("inspect"));
    cloudActionSelect_->addItem(quesail::trText(QStringLiteral("预览消息 (Peek)")), QStringLiteral("peek"));
    cloudActionSelect_->addItem(quesail::trText(QStringLiteral("检查死信 (DLQ)")), QStringLiteral("dlq"));
    cloudActionSelect_->addItem(quesail::trText(QStringLiteral("发送消息 (Publish)")), QStringLiteral("publish"));
    cloudActionSelect_->addItem(quesail::trText(QStringLiteral("重放死信 (Replay)")), QStringLiteral("replay"));

    cloudNamespaceInput_ = new TextInput(page);
    cloudNamespaceInput_->setPlaceholderText(quesail::trText(QStringLiteral("Pulsar 命名空间或 GCP Project")));
    cloudResourceInput_ = new TextInput(initialTarget, page);
    cloudResourceInput_->setPlaceholderText(quesail::trText(QStringLiteral("Topic / Queue / Entity 名称")));
    cloudSubscriptionInput_ = new TextInput(page);
    cloudSubscriptionInput_->setPlaceholderText(quesail::trText(QStringLiteral("Subscription / 消费组（可选）")));
    cloudCountSpin_ = new NumberInput(page);
    cloudCountSpin_->setRange(1, quesail::kMaxMqMessages);
    cloudCountSpin_->setValue(10);
    cloudPayloadInput_ = new MultiLineInput(page);
    cloudPayloadInput_->setPlaceholderText(quesail::trText(QStringLiteral("发布/重放时的 JSON 消息体（可选）")));
    cloudPayloadInput_->setMaximumHeight(80);

    form->addRow(quesail::trText(QStringLiteral("Broker 类型")), cloudKindSelect_);
    form->addRow(quesail::trText(QStringLiteral("操作")), cloudActionSelect_);
    form->addRow(quesail::trText(QStringLiteral("命名空间 / 项目")), cloudNamespaceInput_);
    form->addRow(quesail::trText(QStringLiteral("Topic / Queue")), cloudResourceInput_);
    form->addRow(quesail::trText(QStringLiteral("Subscription")), cloudSubscriptionInput_);
    form->addRow(quesail::trText(QStringLiteral("条数")), cloudCountSpin_);
    form->addRow(quesail::trText(QStringLiteral("载荷")), cloudPayloadInput_);
    layout->addLayout(form);

    cloudEndpointLabel_ = new QLabel(QStringLiteral("-"), page);
    cloudEndpointLabel_->setObjectName(QStringLiteral("cloudMqEndpointLabel"));
    cloudEndpointLabel_->setProperty("i18nSkip", true);
    layout->addWidget(cloudEndpointLabel_);

    auto *btns = new QHBoxLayout;
    auto *genBtn = new Button(quesail::trText(QStringLiteral("生成管理命令")), QStringLiteral("cloudGenBtn"), Icon::Format, page);
    auto *copyBtn = new Button(quesail::trText(QStringLiteral("复制命令")), QStringLiteral("cloudCopyBtn"), Icon::Copy, page);
    auto *execBtn = new PushButton(quesail::trText(QStringLiteral("发送至查询页")), page);
    btns->addWidget(genBtn);
    btns->addWidget(copyBtn);
    btns->addStretch(1);
    btns->addWidget(execBtn);
    layout->addLayout(btns);

    cloudPreviewEdit_ = new MultiLineInput(page);
    cloudPreviewEdit_->setObjectName(QStringLiteral("cloudPreviewEdit"));
    cloudPreviewEdit_->setReadOnly(true);
    layout->addWidget(cloudPreviewEdit_, 1);

    connect(cloudKindSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        refreshCloudMqPreview();
    });
    connect(cloudActionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        refreshCloudMqPreview();
    });
    connect(genBtn, &QToolButton::clicked, this, &MqTopologyDlqDialog::refreshCloudMqPreview);
    connect(copyBtn, &QToolButton::clicked, this, [this] {
        copyText(cloudPreviewEdit_->toPlainText(), quesail::trText(QStringLiteral("已复制云 MQ 命令")));
    });
    connect(execBtn, &QPushButton::clicked, this, [this] {
        refreshCloudMqPreview();
        const QString act = cloudActionSelect_->currentData().toString();
        emitExecute(cloudPreviewEdit_->toPlainText(), act == QLatin1String("publish") || act == QLatin1String("replay"));
    });
    return page;
}

void MqTopologyDlqDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(
        QStringLiteral(
            "QLabel#mqTopoReadOnlyBadge { background:%1; color:%2; border:1px solid %3; border-radius:4px; padding:2px 8px; font-weight:600; }"
            "QLabel#mqTopoWarningLabel { color:%4; }"
            "QLabel#cloudMqEndpointLabel { background:%5; color:%6; border:1px solid %7; border-radius:4px; padding:4px 8px; }"
            "QLabel#mqTopoStatusLabel { color:%8; }"
            "QGroupBox { border:1px solid %7; border-radius:6px; margin-top:8px; padding-top:8px; color:%9; }"
            "QGroupBox::title { subcontrol-origin:margin; left:8px; padding:0 4px; }")
            .arg(c.badgeProdBg, c.badgeProdFg, c.borderSubtle, c.danger,
                 c.bgSubtle, c.textPrimary, c.borderSubtle, c.textSecondary, c.textPrimary));
}

int MqTopologyDlqDialog::activeTabIndex() const {
    return tabs_ ? tabs_->currentIndex() : 0;
}

QString MqTopologyDlqDialog::currentCommandPreview() const {
    switch (activeTabIndex()) {
    case kTabRabbitMq: return rmqPreviewEdit_ ? rmqPreviewEdit_->toPlainText() : QString();
    case kTabRocketMq: return rkPreviewEdit_ ? rkPreviewEdit_->toPlainText() : QString();
    case kTabNats: return natsPreviewEdit_ ? natsPreviewEdit_->toPlainText() : QString();
    case kTabCloudMq: return cloudPreviewEdit_ ? cloudPreviewEdit_->toPlainText() : QString();
    default: return lastPreviewText_;
    }
}

void MqTopologyDlqDialog::refreshRabbitMqTopologyPreview() {
    quesail::RabbitMqTopologyRequest req;
    req.vhost = rmqVhostInput_ ? rmqVhostInput_->text() : QStringLiteral("/");
    req.resource = rmqResourceSelect_ ? rmqResourceSelect_->currentData().toString() : QStringLiteral("bindings");
    req.filterName = rmqFilterInput_ ? rmqFilterInput_->text() : QString();
    const auto cmd = quesail::buildRabbitMqTopologyCommand(req);
    if (rmqPreviewEdit_)
        rmqPreviewEdit_->setPlainText(cmd.valid ? cmd.commandText : cmd.error);
    lastPreviewText_ = cmd.valid ? cmd.commandText : cmd.error;
    if (rmqWarningLabel_)
        rmqWarningLabel_->clear();
    if (statusLabel_) {
        statusLabel_->setText(cmd.valid ? quesail::trText(QStringLiteral("已生成 RabbitMQ 拓扑请求：%1")).arg(QString::fromUtf8(cmd.httpPath))
                                        : cmd.error);
    }
}

void MqTopologyDlqDialog::refreshRabbitMqDlqPreview() {
    quesail::RabbitMqDlqReplaySpec spec;
    spec.vhost = rmqVhostInput_ ? rmqVhostInput_->text() : QStringLiteral("/");
    spec.dlqName = rmqDlqNameInput_ ? rmqDlqNameInput_->text() : QString();
    spec.targetExchange = rmqTargetExchangeInput_ ? rmqTargetExchangeInput_->text() : QStringLiteral("amq.default");
    spec.targetRoutingKey = rmqTargetKeyInput_ ? rmqTargetKeyInput_->text() : QString();
    spec.count = rmqReplayCountSpin_ ? rmqReplayCountSpin_->value() : 10;
    spec.requeueOnError = rmqRequeueCheck_ && rmqRequeueCheck_->isChecked();
    const auto cmd = quesail::buildRabbitMqDlqReplayCommand(readOnly_, spec);
    if (rmqPreviewEdit_)
        rmqPreviewEdit_->setPlainText(cmd.valid ? cmd.commandText : cmd.error);
    lastPreviewText_ = cmd.valid ? cmd.commandText : cmd.error;
    if (rmqWarningLabel_)
        rmqWarningLabel_->setText(cmd.valid ? cmd.warning : cmd.error);
    if (statusLabel_)
        statusLabel_->setText(cmd.valid ? quesail::trText(QStringLiteral("已生成 DLQ 重放命令")) : cmd.error);
}

void MqTopologyDlqDialog::refreshRocketMqDlqPreview() {
    quesail::RocketMqDlqSpec spec;
    spec.consumerGroup = rkGroupInput_ ? rkGroupInput_->text() : QString();
    spec.broker = rkBrokerInput_ ? rkBrokerInput_->text() : QString();
    spec.targetTopic = rkTargetTopicInput_ ? rkTargetTopicInput_->text() : QString();
    spec.count = rkDlqCountSpin_ ? rkDlqCountSpin_->value() : 16;
    spec.replay = rkReplayCheck_ && rkReplayCheck_->isChecked();
    const auto cmd = quesail::buildRocketMqDlqCommand(readOnly_, spec);
    if (rkPreviewEdit_)
        rkPreviewEdit_->setPlainText(cmd.valid ? cmd.commandText : cmd.error);
    lastPreviewText_ = cmd.valid ? cmd.commandText : cmd.error;
    if (statusLabel_)
        statusLabel_->setText(cmd.valid ? (cmd.warning.isEmpty() ? quesail::trText(QStringLiteral("已生成 RocketMQ DLQ 命令")) : cmd.warning)
                                        : cmd.error);
}

void MqTopologyDlqDialog::refreshRocketMqTracePreview() {
    quesail::RocketMqTraceSpec spec;
    spec.topic = rkTraceTopicInput_ ? rkTraceTopicInput_->text() : QString();
    spec.msgId = rkTraceMsgIdInput_ ? rkTraceMsgIdInput_->text() : QString();
    spec.key = rkTraceKeyInput_ ? rkTraceKeyInput_->text() : QString();
    const auto cmd = quesail::buildRocketMqTraceCommand(spec);
    if (rkPreviewEdit_)
        rkPreviewEdit_->setPlainText(cmd.valid ? cmd.commandText : cmd.error);
    lastPreviewText_ = cmd.valid ? cmd.commandText : cmd.error;
    if (statusLabel_)
        statusLabel_->setText(cmd.valid ? quesail::trText(QStringLiteral("已生成消息轨迹查询")) : cmd.error);
}

void MqTopologyDlqDialog::refreshNatsPreview() {
    quesail::NatsStreamConfigSpec spec;
    spec.stream = natsStreamInput_ ? natsStreamInput_->text() : QString();
    if (natsSubjectsInput_) {
        spec.subjects = natsSubjectsInput_->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
    }
    spec.retention = natsRetentionSelect_ ? natsRetentionSelect_->currentData().toString() : QStringLiteral("limits");
    spec.storage = natsStorageSelect_ ? natsStorageSelect_->currentData().toString() : QStringLiteral("file");
    spec.discard = natsDiscardSelect_ ? natsDiscardSelect_->currentData().toString() : QStringLiteral("old");
    spec.maxAgeSeconds = natsMaxAgeSpin_ ? natsMaxAgeSpin_->value() : 0;
    spec.updateConsumer = natsConsumerModeCheck_ && natsConsumerModeCheck_->isChecked();
    spec.consumerName = natsConsumerNameInput_ ? natsConsumerNameInput_->text() : QString();
    spec.ackPolicy = natsAckPolicySelect_ ? natsAckPolicySelect_->currentData().toString() : QStringLiteral("explicit");
    spec.maxDeliver = natsMaxDeliverSpin_ ? natsMaxDeliverSpin_->value() : 5;
    spec.ackWaitSeconds = natsAckWaitSpin_ ? natsAckWaitSpin_->value() : 30;
    const auto cmd = quesail::buildNatsStreamConfigCommand(readOnly_, spec);
    if (natsPreviewEdit_)
        natsPreviewEdit_->setPlainText(cmd.valid ? cmd.commandText : cmd.error);
    lastPreviewText_ = cmd.valid ? cmd.commandText : cmd.error;
    if (statusLabel_)
        statusLabel_->setText(cmd.valid ? quesail::trText(QStringLiteral("已生成 NATS JetStream 配置命令")) : cmd.error);
}

void MqTopologyDlqDialog::refreshCloudMqPreview() {
    quesail::CloudMqCommandRequest req;
    req.kind = cloudKindSelect_
        ? static_cast<quesail::DatabaseKind>(cloudKindSelect_->currentData().toInt())
        : quesail::DatabaseKind::Pulsar;
    req.action = cloudActionSelect_ ? cloudActionSelect_->currentData().toString() : QStringLiteral("list");
    req.namespaceOrProject = cloudNamespaceInput_ ? cloudNamespaceInput_->text() : QString();
    req.resource = cloudResourceInput_ ? cloudResourceInput_->text() : QString();
    req.subscriptionOrGroup = cloudSubscriptionInput_ ? cloudSubscriptionInput_->text() : QString();
    req.count = cloudCountSpin_ ? cloudCountSpin_->value() : 10;
    req.payload = cloudPayloadInput_ ? cloudPayloadInput_->toPlainText() : QString();
    const auto spec = quesail::buildCloudMqCommandSpec(readOnly_, req);
    if (cloudEndpointLabel_) {
        cloudEndpointLabel_->setText(spec.valid
            ? QStringLiteral("%1  %2  (%3)").arg(spec.httpMethod, QString::fromUtf8(spec.httpPath), spec.operationSummary)
            : spec.error);
    }
    if (cloudPreviewEdit_)
        cloudPreviewEdit_->setPlainText(spec.valid ? spec.commandText : spec.error);
    lastPreviewText_ = spec.valid ? spec.commandText : spec.error;
    if (statusLabel_)
        statusLabel_->setText(spec.valid ? spec.operationSummary : spec.error);
}

void MqTopologyDlqDialog::emitExecute(const QString &commandText, bool isWrite) {
    if (isWrite && readOnly_) {
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("当前为只读连接，禁止执行写操作")));
        return;
    }
    if (commandText.trimmed().isEmpty())
        return;
    if (executeCallback_)
        executeCallback_(commandText);
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已发送命令至查询页")));
}

void MqTopologyDlqDialog::copyText(const QString &text, const QString &statusMsg) {
    if (auto *clip = QApplication::clipboard())
        clip->setText(text);
    if (statusLabel_)
        statusLabel_->setText(statusMsg);
}

void openMqExtendedToolsMenu(QWidget *parent,
                             QWidget *anchorWidget,
                             quesail::DatabaseKind kind,
                             const QString &vhost,
                             const QString &currentTarget,
                             bool readOnly,
                             std::function<void(const QString &commandJsonText)> onExecuteDraft) {
    ContextMenu menu(parent);
    menu.setObjectName(QStringLiteral("mqExtendedToolsMenu"));
    addIconAction(menu, Icon::Network, QStringLiteral("拓扑与死信管理"), parent,
                  [parent, kind, vhost, currentTarget, readOnly, onExecuteDraft] {
                      auto *dlg = new MqTopologyDlqDialog(kind, vhost, currentTarget, readOnly, onExecuteDraft, parent);
                      dlg->setAttribute(Qt::WA_DeleteOnClose);
                      dlg->show();
                  });
    addIconAction(menu, Icon::Run, QStringLiteral("实时消息流监听"), parent,
                  [parent, kind, currentTarget] {
                      auto *dlg = new MqLiveTailDialog(kind, currentTarget, {}, parent);
                      dlg->setAttribute(Qt::WA_DeleteOnClose);
                      dlg->show();
                  });
    addIconAction(menu, Icon::Message, QStringLiteral("MQTT 实时主题树与调试器"), parent,
                  [parent, readOnly, onExecuteDraft] {
                      auto *dlg = new MqMqttDebuggerDialog(
                          readOnly,
                          [onExecuteDraft](const QJsonObject &cmd) {
                              if (!onExecuteDraft)
                                  return;
                              onExecuteDraft(QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Indented)));
                          },
                          parent);
                      dlg->setAttribute(Qt::WA_DeleteOnClose);
                      dlg->show();
                  });
    const QPoint pos = anchorWidget
        ? anchorWidget->mapToGlobal(QPoint(0, anchorWidget->height()))
        : QCursor::pos();
    menu.execAt(pos, anchorWidget);
}
