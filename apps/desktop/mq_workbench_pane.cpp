#include "mq_workbench_pane.hpp"
#include "mq_topology_dlq_dialog.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/kafka_commands.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "query_session_controller.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace {
using namespace quesail::ui;
using Icon = quesail::ui::QuickActionIcon;

constexpr int kTabOverview = 0;
constexpr int kTabMessages = 1;
constexpr int kTabGroups = 2;
constexpr int kTabPublish = 3;

QTableWidget *makeReadOnlyTable(const QStringList &headers, QWidget *parent = nullptr) {
    auto *table = new QTableWidget(0, headers.size(), parent);
    QStringList translated;
    translated.reserve(headers.size());
    for (const auto &header : headers)
        translated << quesail::trText(header);
    table->setHorizontalHeaderLabels(translated);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

SqlEditor *makeMqJsonEditor(bool readOnly, QWidget *parent = nullptr) {
    auto *editor = new SqlEditor(parent);
    editor->setDiagnosticContext(quesail::DatabaseKind::Elasticsearch);
    editor->setReadOnly(readOnly);
    return editor;
}

QFrame *makeSummaryCard(const QString &objectName,
                        const QString &title,
                        QLabel **valueOut,
                        QWidget *parent = nullptr) {
    auto *card = new QFrame(parent);
    card->setObjectName(objectName);
    card->setProperty("mqStatCard", true);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(4);
    auto *titleLbl = new QLabel(quesail::trText(title));
    titleLbl->setProperty("mqCardTitle", true);
    auto *valueLbl = new QLabel(QStringLiteral("-"));
    valueLbl->setProperty("mqCardValue", true);
    valueLbl->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(valueLbl, 4, true);
    layout->addWidget(titleLbl);
    layout->addWidget(valueLbl);
    if (valueOut)
        *valueOut = valueLbl;
    return card;
}

std::optional<qint64> parseOptionalTimestampMs(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return std::nullopt;
    bool ok = false;
    const qint64 num = trimmed.toLongLong(&ok);
    if (ok)
        return num;
    const QDateTime dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
    if (dt.isValid())
        return dt.toMSecsSinceEpoch();
    const QDateTime dtPlain = QDateTime::fromString(trimmed, Qt::ISODate);
    if (dtPlain.isValid())
        return dtPlain.toMSecsSinceEpoch();
    return -1; // Triggers validation error downstream.
}

} // namespace

MqWorkbenchPane::MqWorkbenchPane(const quesail::ConnectionProfile &profile,
                                 quesail::QueryService &service,
                                 ResolveProfile resolveProfile,
                                 std::function<void(const QString &)> openQueryDraft,
                                 std::function<void()> onCatalogMutated,
                                 QWidget *parent)
    : WorkspacePane(parent),
      driverKind_(profile.driver),
      service_(&service),
      resolveProfile_(std::move(resolveProfile)),
      openQueryDraft_(std::move(openQueryDraft)),
      onCatalogMutated_(std::move(onCatalogMutated)),
      sessionId_(QuerySessionController::createLocalResultSessionId()),
      readOnly_(profile.readOnly),
      connectionName_(profile.name),
      activeVhost_(profile.database.trimmed().isEmpty() ? QStringLiteral("/") : profile.database.trimmed()) {
    profileId = profile.id;
    database = profile.database;
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("mqWorkbenchPane"));

    setupUi();

    if (service_) {
        connect(service_.data(), &quesail::QueryService::completed,
                this, &MqWorkbenchPane::handleOutcome);
    }
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    updateProtocolVisibility();
    refreshThemeStyles();
    updateControls();
}

MqWorkbenchPane::~MqWorkbenchPane() {
    disconnect();
}

void MqWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // Header
    auto *header = new QHBoxLayout;
    compactToolbarRow(header, 0, 0, 0);

    titleLabel_ = new QLabel(connectionName_);
    titleLabel_->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(titleLabel_, 1, true);
    header->addWidget(titleLabel_);

    protocolBadge_ = new QLabel(quesail::mqProtocolDisplayName(driverKind_));
    protocolBadge_->setObjectName(QStringLiteral("mqProtocolBadge"));
    protocolBadge_->setProperty("i18nSkip", true);
    header->addWidget(protocolBadge_);

    readOnlyBadge_ = new QLabel(quesail::trText(QStringLiteral("只读连接")), this);
    readOnlyBadge_->setObjectName(QStringLiteral("mqReadOnlyBadge"));
    header->addWidget(readOnlyBadge_);
    readOnlyBadge_->setVisible(readOnly_);

    vhostLabel_ = new QLabel(quesail::trText(QStringLiteral("虚拟主机")));
    vhostSelect_ = new Select;
    vhostSelect_->setObjectName(QStringLiteral("mqVhostSelect"));
    vhostSelect_->setMinimumWidth(120);
    vhostSelect_->addItem(activeVhost_, activeVhost_);
    header->addWidget(vhostLabel_);
    header->addWidget(vhostSelect_);

    header->addStretch(1);

    openQueryBtn_ = new Button(QStringLiteral("打开 JSON 命令"), QStringLiteral("mqWorkbenchOpenQuery"), Icon::Query);
    connect(openQueryBtn_, &QToolButton::clicked, this, &MqWorkbenchPane::openCurrentDraftInQueryTab);
    header->addWidget(openQueryBtn_);

    auto *extToolsBtn = new Button(QStringLiteral("扩展工具"), QStringLiteral("mqWorkbenchExtTools"), Icon::Network, this);
    connect(extToolsBtn, &QToolButton::clicked, this, [this, extToolsBtn] {
        openMqExtendedToolsMenu(this, extToolsBtn, driverKind_, activeVhost_, currentTarget(), readOnly_, openQueryDraft_);
    });
    header->addWidget(extToolsBtn);

    refreshTabBtn_ = new Button(QStringLiteral("刷新当前页"), QStringLiteral("mqWorkbenchRefresh"), Icon::Refresh);
    connect(refreshTabBtn_, &QToolButton::clicked, this, [this] {
        if (!tabs_) return;
        switch (tabs_->currentIndex()) {
        case kTabOverview: loadOverview(); break;
        case kTabMessages: fetchMessages(); break;
        case kTabGroups: loadGroupsSection(); break;
        default: break;
        }
    });
    header->addWidget(refreshTabBtn_);
    root->addLayout(header);

    tabs_ = new QTabWidget;
    tabs_->setObjectName(QStringLiteral("mqWorkbenchTabs"));
    tabs_->addTab(buildOverviewTab(), quesail::trText(QStringLiteral("集群与主题队列")));
    tabs_->addTab(buildMessagesTab(), quesail::trText(QStringLiteral("消息浏览")));
    tabs_->addTab(buildGroupsTab(), quesail::trText(QStringLiteral("消费组与积压")));
    tabs_->addTab(buildPublishTab(), quesail::trText(QStringLiteral("生产与测试发送")));
    root->addWidget(tabs_, 1);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")));
    statusLabel_->setObjectName(QStringLiteral("mqWorkbenchStatus"));
    root->addWidget(statusLabel_);

    connect(vhostSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        const QString next = vhostSelect_->currentText().trimmed();
        if (next.isEmpty() || next == activeVhost_)
            return;
        activeVhost_ = next;
        tabLoadedMask_ = 0;
        loadOverview();
    });

    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        const int bit = 1 << index;
        if (tabLoadedMask_ & bit) return;
        tabLoadedMask_ |= bit;
        switch (index) {
        case kTabOverview: loadOverview(); break;
        case kTabGroups: loadGroupsSection(); break;
        default: break;
        }
    });
}

QWidget *MqWorkbenchPane::buildOverviewTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *cardsRow = new QHBoxLayout;
    cardsRow->setSpacing(8);
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("mqCardNodes"), QStringLiteral("节点 / Broker"), &cardNodesValue_));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("mqCardTopics"), QStringLiteral("主题 / 队列"), &cardTopicsValue_));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("mqCardGroups"), QStringLiteral("消费组 / 订阅"), &cardGroupsValue_));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("mqCardLag"), QStringLiteral("总积压 / 待处理"), &cardLagValue_));
    layout->addLayout(cardsRow);

    auto *toolbar = new QHBoxLayout;
    compactToolbarRow(toolbar, 0, 0, 0);
    overviewFilterInput_ = new TextInput;
    overviewFilterInput_->setObjectName(QStringLiteral("mqOverviewFilterInput"));
    overviewFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("按名称、节点或状态过滤")));

    createTopicBtn_ = new Button(QStringLiteral("新建 Topic"), QStringLiteral("mqCreateTopicBtn"), Icon::Add);
    overviewBrowseBtn_ = new Button(QStringLiteral("浏览消息"), QStringLiteral("mqOverviewBrowseBtn"), Icon::Search);
    overviewGroupsBtn_ = new Button(QStringLiteral("查看消费组"), QStringLiteral("mqOverviewGroupsBtn"), Icon::Users);
    overviewPublishBtn_ = new Button(QStringLiteral("发送测试消息"), QStringLiteral("mqOverviewPublishBtn"), Icon::Message);
    overviewRefreshBtn_ = new Button(QStringLiteral("刷新"), QStringLiteral("mqOverviewRefreshBtn"), Icon::Refresh);

    toolbar->addWidget(overviewFilterInput_, 1);
    toolbar->addWidget(createTopicBtn_);
    toolbar->addWidget(overviewBrowseBtn_);
    toolbar->addWidget(overviewGroupsBtn_);
    toolbar->addWidget(overviewPublishBtn_);
    toolbar->addWidget(overviewRefreshBtn_);
    layout->addLayout(toolbar);

    auto *splitter = new QSplitter(Qt::Vertical);
    QStringList topicHeaders;
    if (driverKind_ == quesail::DatabaseKind::RabbitMq) {
        topicHeaders = QStringList{
            QStringLiteral("队列名称"), QStringLiteral("类型"), QStringLiteral("节点"),
            QStringLiteral("就绪消息"), QStringLiteral("未确认"), QStringLiteral("消费者"), QStringLiteral("状态")
        };
    } else if (driverKind_ == quesail::DatabaseKind::Nats) {
        topicHeaders = QStringList{
            QStringLiteral("Stream 名称"), QStringLiteral("类型"), QStringLiteral("消息数"),
            QStringLiteral("详情"), QStringLiteral("状态")
        };
    } else {
        topicHeaders = QStringList{
            QStringLiteral("Topic 名称"), QStringLiteral("类型"), QStringLiteral("分区 / 队列数"),
            QStringLiteral("状态"), QStringLiteral("详情")
        };
    }
    topicsTable_ = makeReadOnlyTable(topicHeaders);
    topicsTable_->setObjectName(QStringLiteral("mqTopicsTable"));
    topicsTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    splitter->addWidget(topicsTable_);

    nodesTable_ = makeReadOnlyTable({
        QStringLiteral("节点 ID"), QStringLiteral("名称"), QStringLiteral("集群 / 类型"),
        QStringLiteral("地址 / 版本"), QStringLiteral("详情")
    });
    nodesTable_->setObjectName(QStringLiteral("mqNodesTable"));
    splitter->addWidget(nodesTable_);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);

    connect(overviewFilterInput_, &QLineEdit::textChanged, this, &MqWorkbenchPane::renderTopicsTable);
    connect(createTopicBtn_, &QToolButton::clicked, this, &MqWorkbenchPane::openCreateTopicDialog);
    connect(overviewRefreshBtn_, &QToolButton::clicked, this, &MqWorkbenchPane::loadOverview);
    connect(topicsTable_, &QTableWidget::itemSelectionChanged, this, &MqWorkbenchPane::updateControls);
    connect(topicsTable_, &QWidget::customContextMenuRequested, this, &MqWorkbenchPane::showTopicsContextMenu);
    connect(topicsTable_, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        if (const auto entry = selectedTopicEntry())
            openSection(QStringLiteral("messages"), entry->name);
    });
    connect(overviewBrowseBtn_, &QToolButton::clicked, this, [this] {
        const auto entry = selectedTopicEntry();
        openSection(QStringLiteral("messages"), entry ? entry->name : QString());
    });
    connect(overviewGroupsBtn_, &QToolButton::clicked, this, [this] {
        const auto entry = selectedTopicEntry();
        openSection(QStringLiteral("groups"), entry ? entry->name : QString());
    });
    connect(overviewPublishBtn_, &QToolButton::clicked, this, [this] {
        const auto entry = selectedTopicEntry();
        openSection(QStringLiteral("publish"), entry ? entry->name : QString());
    });

    return page;
}

QWidget *MqWorkbenchPane::buildMessagesTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("目标"))));
    msgTargetSelect_ = new Select;
    msgTargetSelect_->setObjectName(QStringLiteral("mqMsgTargetSelect"));
    msgTargetSelect_->setEditable(true);
    msgTargetSelect_->setMinimumWidth(190);
    topRow->addWidget(msgTargetSelect_);

    // Kafka protocol controls
    kafkaMsgBar_ = new QWidget;
    auto *kafkaRow = new QHBoxLayout(kafkaMsgBar_);
    compactToolbarRow(kafkaRow, 0, 0, 0);
    kafkaRow->addWidget(new QLabel(quesail::trText(QStringLiteral("分区"))));
    kafkaPartitionInput_ = new NumberInput;
    kafkaPartitionInput_->setObjectName(QStringLiteral("mqKafkaPartitionInput"));
    kafkaPartitionInput_->setRange(0, 999999);
    kafkaPartitionInput_->setValue(0);
    kafkaRow->addWidget(kafkaPartitionInput_);

    kafkaOffsetModeSelect_ = new Select;
    kafkaOffsetModeSelect_->setObjectName(QStringLiteral("mqKafkaOffsetModeSelect"));
    kafkaOffsetModeSelect_->addItem(quesail::trText(QStringLiteral("最早位点")), QStringLiteral("earliest"));
    kafkaOffsetModeSelect_->addItem(quesail::trText(QStringLiteral("指定位点")), QStringLiteral("offset"));
    kafkaOffsetModeSelect_->addItem(quesail::trText(QStringLiteral("最新实时")), QStringLiteral("latest"));
    kafkaOffsetModeSelect_->addItem(quesail::trText(QStringLiteral("时间窗口")), QStringLiteral("timestamp"));
    kafkaRow->addWidget(kafkaOffsetModeSelect_);

    kafkaOffsetInput_ = new TextInput(QStringLiteral("0"));
    kafkaOffsetInput_->setObjectName(QStringLiteral("mqKafkaOffsetInput"));
    kafkaOffsetInput_->setMaximumWidth(100);
    kafkaOffsetInput_->setPlaceholderText(quesail::trText(QStringLiteral("Offset")));
    kafkaRow->addWidget(kafkaOffsetInput_);

    kafkaSecondsInput_ = new NumberInput;
    kafkaSecondsInput_->setObjectName(QStringLiteral("mqKafkaSecondsInput"));
    kafkaSecondsInput_->setRange(1, 60);
    kafkaSecondsInput_->setValue(5);
    kafkaSecondsInput_->setSuffix(quesail::trText(QStringLiteral(" 秒")));
    kafkaRow->addWidget(kafkaSecondsInput_);

    kafkaStartTsInput_ = new TextInput;
    kafkaStartTsInput_->setObjectName(QStringLiteral("mqKafkaStartTsInput"));
    kafkaStartTsInput_->setMaximumWidth(135);
    kafkaStartTsInput_->setPlaceholderText(quesail::trText(QStringLiteral("起始毫秒或 ISO")));
    kafkaEndTsInput_ = new TextInput;
    kafkaEndTsInput_->setObjectName(QStringLiteral("mqKafkaEndTsInput"));
    kafkaEndTsInput_->setMaximumWidth(135);
    kafkaEndTsInput_->setPlaceholderText(quesail::trText(QStringLiteral("结束毫秒或 ISO")));
    kafkaRow->addWidget(kafkaStartTsInput_);
    kafkaRow->addWidget(kafkaEndTsInput_);

    kafkaKeyInput_ = new TextInput;
    kafkaKeyInput_->setObjectName(QStringLiteral("mqKafkaKeyInput"));
    kafkaKeyInput_->setMaximumWidth(120);
    kafkaKeyInput_->setPlaceholderText(quesail::trText(QStringLiteral("Key 精确过滤")));
    kafkaRow->addWidget(kafkaKeyInput_);

    kafkaPreviewHintLabel_ = new QLabel(quesail::trText(QStringLiteral("安全预览（不提交消费组位点）")));
    kafkaPreviewHintLabel_->setObjectName(QStringLiteral("mqKafkaPreviewHint"));
    kafkaRow->addWidget(kafkaPreviewHintLabel_);
    topRow->addWidget(kafkaMsgBar_);

    // RabbitMQ protocol controls
    rabbitMsgBar_ = new QWidget;
    auto *rabbitRow = new QHBoxLayout(rabbitMsgBar_);
    compactToolbarRow(rabbitRow, 0, 0, 0);
    rabbitRow->addWidget(new QLabel(quesail::trText(QStringLiteral("确认策略"))));
    rabbitAckModeSelect_ = new Select;
    rabbitAckModeSelect_->setObjectName(QStringLiteral("mqRabbitAckModeSelect"));
    rabbitAckModeSelect_->addItem(quesail::trText(QStringLiteral("ack_requeue_true (安全预览)")),
                                  QStringLiteral("ack_requeue_true"));
    rabbitAckModeSelect_->addItem(quesail::trText(QStringLiteral("ack_requeue_false (确认出队)")),
                                  QStringLiteral("ack_requeue_false"));
    rabbitAckModeSelect_->addItem(quesail::trText(QStringLiteral("reject_requeue_true (拒绝重入队)")),
                                  QStringLiteral("reject_requeue_true"));
    rabbitRow->addWidget(rabbitAckModeSelect_);
    rabbitKeyInput_ = new TextInput;
    rabbitKeyInput_->setObjectName(QStringLiteral("mqRabbitKeyInput"));
    rabbitKeyInput_->setMaximumWidth(140);
    rabbitKeyInput_->setPlaceholderText(quesail::trText(QStringLiteral("Routing Key 过滤")));
    rabbitRow->addWidget(rabbitKeyInput_);
    topRow->addWidget(rabbitMsgBar_);

    // RocketMQ protocol controls
    rocketMsgBar_ = new QWidget;
    auto *rocketRow = new QHBoxLayout(rocketMsgBar_);
    compactToolbarRow(rocketRow, 0, 0, 0);
    rocketBrokerInput_ = new TextInput;
    rocketBrokerInput_->setObjectName(QStringLiteral("mqRocketBrokerInput"));
    rocketBrokerInput_->setMaximumWidth(130);
    rocketBrokerInput_->setPlaceholderText(quesail::trText(QStringLiteral("Broker 名称")));
    rocketRow->addWidget(rocketBrokerInput_);

    rocketQueueInput_ = new NumberInput;
    rocketQueueInput_->setObjectName(QStringLiteral("mqRocketQueueInput"));
    rocketQueueInput_->setRange(0, 1024);
    rocketQueueInput_->setPrefix(QStringLiteral("Q"));
    rocketRow->addWidget(rocketQueueInput_);

    rocketQueryModeSelect_ = new Select;
    rocketQueryModeSelect_->setObjectName(QStringLiteral("mqRocketQueryModeSelect"));
    rocketQueryModeSelect_->addItem(quesail::trText(QStringLiteral("按队列位点")), QStringLiteral("offset"));
    rocketQueryModeSelect_->addItem(quesail::trText(QStringLiteral("按 Key 查询")), QStringLiteral("key"));
    rocketQueryModeSelect_->addItem(quesail::trText(QStringLiteral("按 MsgId 过滤")), QStringLiteral("msgid"));
    rocketRow->addWidget(rocketQueryModeSelect_);

    rocketQueryInput_ = new TextInput(QStringLiteral("earliest"));
    rocketQueryInput_->setObjectName(QStringLiteral("mqRocketQueryInput"));
    rocketQueryInput_->setMaximumWidth(170);
    rocketQueryInput_->setPlaceholderText(quesail::trText(QStringLiteral("位点 / Key / MsgId")));
    rocketRow->addWidget(rocketQueryInput_);
    topRow->addWidget(rocketMsgBar_);

    // NATS protocol controls
    natsMsgBar_ = new QWidget;
    auto *natsRow = new QHBoxLayout(natsMsgBar_);
    compactToolbarRow(natsRow, 0, 0, 0);
    natsSubjectInput_ = new TextInput;
    natsSubjectInput_->setObjectName(QStringLiteral("mqNatsSubjectInput"));
    natsSubjectInput_->setMaximumWidth(180);
    natsSubjectInput_->setPlaceholderText(quesail::trText(QStringLiteral("Subject 过滤（可选）")));
    natsRow->addWidget(natsSubjectInput_);
    natsSeqInput_ = new TextInput;
    natsSeqInput_->setObjectName(QStringLiteral("mqNatsSeqInput"));
    natsSeqInput_->setMaximumWidth(110);
    natsSeqInput_->setPlaceholderText(quesail::trText(QStringLiteral("起始序号")));
    natsRow->addWidget(natsSeqInput_);
    topRow->addWidget(natsMsgBar_);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("条数"))));
    msgCountInput_ = new NumberInput;
    msgCountInput_->setObjectName(QStringLiteral("mqMsgCountInput"));
    msgCountInput_->setRange(1, quesail::kMaxMqMessages);
    msgCountInput_->setValue(20);
    topRow->addWidget(msgCountInput_);

    msgFetchBtn_ = new Button(QStringLiteral("拉取消息"), QStringLiteral("mqMsgFetchBtn"), Icon::Run);
    msgExportBtn_ = new Button(QStringLiteral("导出 JSON"), QStringLiteral("mqMsgExportBtn"), Icon::Export);
    topRow->addWidget(msgFetchBtn_);
    topRow->addWidget(msgExportBtn_);
    topRow->addStretch(1);
    layout->addLayout(topRow);

    auto *filterRow = new QHBoxLayout;
    compactToolbarRow(filterRow, 0, 0, 0);
    msgFilterInput_ = new TextInput;
    msgFilterInput_->setObjectName(QStringLiteral("mqMsgFilterInput"));
    msgFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("本地过滤已拉取消息（匹配 Key、Headers、Body 或 ID）")));
    msgFilterCaseCheck_ = new CheckBox(quesail::trText(QStringLiteral("区分大小写")));
    msgFilterCaseCheck_->setObjectName(QStringLiteral("mqMsgFilterCaseCheck"));
    msgMatchLabel_ = new QLabel(quesail::trText(QStringLiteral("0 条消息")));
    msgMatchLabel_->setObjectName(QStringLiteral("mqMsgMatchLabel"));
    msgMatchLabel_->setProperty("i18nSkip", true);
    filterRow->addWidget(msgFilterInput_, 1);
    filterRow->addWidget(msgFilterCaseCheck_);
    filterRow->addWidget(msgMatchLabel_);
    layout->addLayout(filterRow);

    auto *splitter = new QSplitter(Qt::Horizontal);
    messagesTable_ = makeReadOnlyTable({
        QStringLiteral("#"), QStringLiteral("分区 / 路由"), QStringLiteral("位点 / 序号"),
        QStringLiteral("时间"), QStringLiteral("Key / ID"), QStringLiteral("消息摘要")
    });
    messagesTable_->setObjectName(QStringLiteral("mqMessagesTable"));
    splitter->addWidget(messagesTable_);

    auto *inspector = new QWidget;
    auto *inspLayout = new QVBoxLayout(inspector);
    inspLayout->setContentsMargins(4, 0, 0, 0);
    inspLayout->setSpacing(6);
    msgMetaLabel_ = new QLabel(quesail::trText(QStringLiteral("选择一条消息以查看 Key、Headers 与 JSON Body")));
    msgMetaLabel_->setProperty("i18nSkip", true);
    msgMetaLabel_->setWordWrap(true);
    inspLayout->addWidget(msgMetaLabel_);

    msgInspectorTabs_ = new QTabWidget;
    msgInspectorTabs_->setObjectName(QStringLiteral("mqMsgInspectorTabs"));
    msgBodyEditor_ = makeMqJsonEditor(true);
    msgBodyEditor_->setObjectName(QStringLiteral("mqMsgBodyEditor"));
    msgHeadersEditor_ = makeMqJsonEditor(true);
    msgHeadersEditor_->setObjectName(QStringLiteral("mqMsgHeadersEditor"));
    msgKeyEditor_ = makeMqJsonEditor(true);
    msgKeyEditor_->setObjectName(QStringLiteral("mqMsgKeyEditor"));
    msgInspectorTabs_->addTab(msgBodyEditor_, quesail::trText(QStringLiteral("Body (JSON)")));
    msgInspectorTabs_->addTab(msgHeadersEditor_, quesail::trText(QStringLiteral("Headers 与属性")));
    msgInspectorTabs_->addTab(msgKeyEditor_, quesail::trText(QStringLiteral("Key")));
    inspLayout->addWidget(msgInspectorTabs_, 1);

    splitter->addWidget(inspector);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter, 1);

    connect(kafkaOffsetModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { updateControls(); });
    connect(rocketQueryModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                const QString mode = rocketQueryModeSelect_->currentData().toString();
                if (mode == QLatin1String("offset") && rocketQueryInput_->text().trimmed().isEmpty())
                    rocketQueryInput_->setText(QStringLiteral("earliest"));
                updateControls();
            });
    connect(msgFetchBtn_, &QToolButton::clicked, this, &MqWorkbenchPane::fetchMessages);
    connect(msgExportBtn_, &QToolButton::clicked, this, &MqWorkbenchPane::exportMessagesJson);
    connect(msgFilterInput_, &QLineEdit::textChanged, this, &MqWorkbenchPane::renderFilteredMessages);
    connect(msgFilterCaseCheck_, &QCheckBox::toggled, this, &MqWorkbenchPane::renderFilteredMessages);
    connect(messagesTable_, &QTableWidget::itemSelectionChanged,
            this, &MqWorkbenchPane::showSelectedMessageInspector);
    connect(msgTargetSelect_, &QComboBox::currentTextChanged, this, [this](const QString &) {
        updateControls();
    });

    return page;
}

QWidget *MqWorkbenchPane::buildGroupsTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("消费组 / Stream"))));
    groupSelect_ = new Select;
    groupSelect_->setObjectName(QStringLiteral("mqGroupSelect"));
    groupSelect_->setEditable(true);
    groupSelect_->setMinimumWidth(180);
    bar->addWidget(groupSelect_);

    groupFilterInput_ = new TextInput;
    groupFilterInput_->setObjectName(QStringLiteral("mqGroupFilterInput"));
    groupFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("过滤消费组或 Topic/队列")));
    bar->addWidget(groupFilterInput_, 1);

    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("积压告警阈值"))));
    lagThresholdInput_ = new NumberInput;
    lagThresholdInput_->setObjectName(QStringLiteral("mqLagThresholdInput"));
    lagThresholdInput_->setRange(1, 100000000);
    lagThresholdInput_->setValue(int(quesail::kDefaultMqLagWarningThreshold));
    bar->addWidget(lagThresholdInput_);

    lagWarningBadge_ = new QLabel(quesail::trText(QStringLiteral("积压正常：0")));
    lagWarningBadge_->setObjectName(QStringLiteral("mqLagWarningBadge"));
    lagWarningBadge_->setProperty("i18nSkip", true);
    bar->addWidget(lagWarningBadge_);

    groupsRefreshBtn_ = new Button(QStringLiteral("刷新"), QStringLiteral("mqGroupsRefreshBtn"), Icon::Refresh);
    groupsCopyBtn_ = new Button(QStringLiteral("复制详情"), QStringLiteral("mqGroupsCopyBtn"), Icon::Copy);
    bar->addWidget(groupsRefreshBtn_);
    bar->addWidget(groupsCopyBtn_);
    layout->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Horizontal);
    groupsTable_ = makeReadOnlyTable({
        QStringLiteral("消费组 / Consumer"), QStringLiteral("作用域"), QStringLiteral("状态")
    });
    groupsTable_->setObjectName(QStringLiteral("mqGroupsTable"));
    splitter->addWidget(groupsTable_);

    lagTable_ = makeReadOnlyTable({
        QStringLiteral("Topic / 队列"), QStringLiteral("分区 / 队列"), QStringLiteral("Leader / 节点"),
        QStringLiteral("已提交位点"), QStringLiteral("最新位点"), QStringLiteral("积压 Lag")
    });
    lagTable_->setObjectName(QStringLiteral("mqLagTable"));
    splitter->addWidget(lagTable_);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    layout->addWidget(splitter, 1);

    connect(groupFilterInput_, &QLineEdit::textChanged, this, [this] {
        renderGroupsTable();
        renderLagTable();
    });
    connect(lagThresholdInput_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) {
        renderLagTable();
    });
    connect(groupsRefreshBtn_, &QToolButton::clicked, this, &MqWorkbenchPane::loadGroupsSection);
    connect(groupsCopyBtn_, &QToolButton::clicked, this, &MqWorkbenchPane::copySelectedGroupDetails);
    connect(groupsTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = groupsTable_->currentRow();
        if (row >= 0) {
            if (auto *item = groupsTable_->item(row, 0)) {
                const QSignalBlocker blocker(groupSelect_);
                groupSelect_->setCurrentText(item->text());
                loadSelectedGroupLag();
            }
        }
    });
    connect(groupSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        loadSelectedGroupLag();
    });

    return page;
}

QWidget *MqWorkbenchPane::buildPublishTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *targetRow = new QHBoxLayout;
    compactToolbarRow(targetRow, 0, 0, 0);
    targetRow->addWidget(new QLabel(quesail::trText(QStringLiteral("目标 Topic / Exchange / Stream"))));
    pubTargetSelect_ = new Select;
    pubTargetSelect_->setObjectName(QStringLiteral("mqPubTargetSelect"));
    pubTargetSelect_->setEditable(true);
    pubTargetSelect_->setMinimumWidth(180);
    if (driverKind_ == quesail::DatabaseKind::RabbitMq)
        pubTargetSelect_->setCurrentText(QStringLiteral("amq.default"));
    targetRow->addWidget(pubTargetSelect_);

    pubPartitionLabel_ = new QLabel(quesail::trText(QStringLiteral("分区 / 队列")));
    pubPartitionInput_ = new NumberInput;
    pubPartitionInput_->setObjectName(QStringLiteral("mqPubPartitionInput"));
    pubPartitionInput_->setRange(-1, 999999);
    pubPartitionInput_->setValue(driverKind_ == quesail::DatabaseKind::RocketMq ? 0 : -1);
    targetRow->addWidget(pubPartitionLabel_);
    targetRow->addWidget(pubPartitionInput_);

    pubBrokerLabel_ = new QLabel(quesail::trText(QStringLiteral("Broker")));
    pubBrokerInput_ = new TextInput;
    pubBrokerInput_->setObjectName(QStringLiteral("mqPubBrokerInput"));
    pubBrokerInput_->setMaximumWidth(130);
    pubBrokerInput_->setPlaceholderText(quesail::trText(QStringLiteral("broker-a")));
    targetRow->addWidget(pubBrokerLabel_);
    targetRow->addWidget(pubBrokerInput_);

    pubTagLabel_ = new QLabel(quesail::trText(QStringLiteral("Tag")));
    pubTagInput_ = new TextInput;
    pubTagInput_->setObjectName(QStringLiteral("mqPubTagInput"));
    pubTagInput_->setMaximumWidth(110);
    pubTagInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选 Tag")));
    targetRow->addWidget(pubTagLabel_);
    targetRow->addWidget(pubTagInput_);

    pubRoutingKeyLabel_ = new QLabel(quesail::trText(QStringLiteral("路由键")));
    pubRoutingKeyInput_ = new TextInput;
    pubRoutingKeyInput_->setObjectName(QStringLiteral("mqPubRoutingKeyInput"));
    pubRoutingKeyInput_->setMaximumWidth(150);
    pubRoutingKeyInput_->setPlaceholderText(quesail::trText(QStringLiteral("Routing Key")));
    pubPersistentCheck_ = new CheckBox(quesail::trText(QStringLiteral("持久化投递")));
    pubPersistentCheck_->setObjectName(QStringLiteral("mqPubPersistentCheck"));
    pubPersistentCheck_->setChecked(true);
    targetRow->addWidget(pubRoutingKeyLabel_);
    targetRow->addWidget(pubRoutingKeyInput_);
    targetRow->addWidget(pubPersistentCheck_);

    pubSubjectLabel_ = new QLabel(quesail::trText(QStringLiteral("Subject")));
    pubSubjectInput_ = new TextInput;
    pubSubjectInput_->setObjectName(QStringLiteral("mqPubSubjectInput"));
    pubSubjectInput_->setMaximumWidth(160);
    pubSubjectInput_->setPlaceholderText(quesail::trText(QStringLiteral("orders.created")));
    pubMsgIdLabel_ = new QLabel(quesail::trText(QStringLiteral("去重 ID")));
    pubMsgIdInput_ = new TextInput;
    pubMsgIdInput_->setObjectName(QStringLiteral("mqPubMsgIdInput"));
    pubMsgIdInput_->setMaximumWidth(130);
    pubMsgIdInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选 MessageId")));
    targetRow->addWidget(pubSubjectLabel_);
    targetRow->addWidget(pubSubjectInput_);
    targetRow->addWidget(pubMsgIdLabel_);
    targetRow->addWidget(pubMsgIdInput_);

    targetRow->addStretch(1);
    layout->addLayout(targetRow);

    auto *actionRow = new QHBoxLayout;
    compactToolbarRow(actionRow, 0, 0, 0);
    actionRow->addWidget(new QLabel(quesail::trText(QStringLiteral("Key"))));
    pubKeyInput_ = new TextInput;
    pubKeyInput_->setObjectName(QStringLiteral("mqPubKeyInput"));
    pubKeyInput_->setMaximumWidth(180);
    pubKeyInput_->setPlaceholderText(quesail::trText(QStringLiteral("消息 Key（可选）")));
    actionRow->addWidget(pubKeyInput_);

    actionRow->addWidget(new QLabel(quesail::trText(QStringLiteral("重复发送"))));
    pubBatchCountInput_ = new NumberInput;
    pubBatchCountInput_->setObjectName(QStringLiteral("mqPubBatchCountInput"));
    pubBatchCountInput_->setRange(1, quesail::kMaxMqPublishBatch);
    pubBatchCountInput_->setValue(1);
    actionRow->addWidget(pubBatchCountInput_);

    pubTemplateBtn_ = new Button(QStringLiteral("模板片段"), QStringLiteral("mqPubTemplateBtn"), Icon::Document);
    pubTemplateMenu_ = attachToolbarMenu(pubTemplateBtn_, Qt::AlignLeft);
    publishTemplates_ = quesail::buildMqTemplatePayloads(driverKind_);
    for (int i = 0; i < publishTemplates_.size(); ++i) {
        addIconAction(*pubTemplateMenu_, Icon::Document, publishTemplates_.at(i).name, this, [this, i] {
            insertPublishTemplate(i);
        });
    }
    pubFormatBtn_ = new Button(QStringLiteral("格式化 JSON"), QStringLiteral("mqPubFormatBtn"), Icon::Format);
    pubSendBtn_ = new Button(QStringLiteral("发送消息"), QStringLiteral("mqPubSendBtn"), Icon::Run);
    pubGenerateDataBtn_ = new Button(QStringLiteral("批量数据生成"), QStringLiteral("mqPubGenerateDataBtn"), Icon::Sequence);

    actionRow->addWidget(pubTemplateBtn_);
    actionRow->addWidget(pubFormatBtn_);
    actionRow->addStretch(1);
    actionRow->addWidget(pubGenerateDataBtn_);
    actionRow->addWidget(pubSendBtn_);
    layout->addLayout(actionRow);

    auto *editorSplitter = new QSplitter(Qt::Horizontal);
    auto *leftBox = new QWidget;
    auto *leftLayout = new QVBoxLayout(leftBox);
    leftLayout->setContentsMargins(0, 0, 4, 0);
    leftLayout->setSpacing(4);
    leftLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("Headers JSON"))));
    pubHeadersEditor_ = makeMqJsonEditor(false);
    pubHeadersEditor_->setObjectName(QStringLiteral("mqPubHeadersEditor"));
    pubHeadersEditor_->setMaximumHeight(120);
    pubHeadersEditor_->setPlainText(QStringLiteral("{\n  \"content-type\": \"application/json\"\n}"));
    leftLayout->addWidget(pubHeadersEditor_);

    leftLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("Payload JSON"))));
    pubPayloadEditor_ = makeMqJsonEditor(false);
    pubPayloadEditor_->setObjectName(QStringLiteral("mqPubPayloadEditor"));
    pubPayloadEditor_->setPlainText(QStringLiteral("{\n  \"event\": \"demo\",\n  \"ok\": true\n}"));
    leftLayout->addWidget(pubPayloadEditor_, 1);
    editorSplitter->addWidget(leftBox);

    auto *rightBox = new QWidget;
    auto *rightLayout = new QVBoxLayout(rightBox);
    rightLayout->setContentsMargins(4, 0, 0, 0);
    rightLayout->setSpacing(4);
    pubResultStatusLabel_ = new QLabel(quesail::trText(QStringLiteral("发送回执将在此展示")));
    pubResultStatusLabel_->setObjectName(QStringLiteral("mqPubResultStatus"));
    pubResultStatusLabel_->setProperty("i18nSkip", true);
    rightLayout->addWidget(pubResultStatusLabel_);
    pubResultEditor_ = makeMqJsonEditor(true);
    pubResultEditor_->setObjectName(QStringLiteral("mqPubResultEditor"));
    rightLayout->addWidget(pubResultEditor_, 1);
    editorSplitter->addWidget(rightBox);
    editorSplitter->setStretchFactor(0, 3);
    editorSplitter->setStretchFactor(1, 2);
    layout->addWidget(editorSplitter, 1);

    connect(pubFormatBtn_, &QToolButton::clicked, this, &MqWorkbenchPane::formatPublishJsonEditors);
    connect(pubSendBtn_, &QToolButton::clicked, this, &MqWorkbenchPane::publishMessages);
    connect(pubGenerateDataBtn_, &QToolButton::clicked, this, [this] {
        emit generateDataRequested(currentTarget());
    });
    auto *shortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), pubPayloadEditor_);
    shortcut->setContext(Qt::WidgetShortcut);
    connect(shortcut, &QShortcut::activated, this, &MqWorkbenchPane::publishMessages);

    return page;
}

void MqWorkbenchPane::updateProtocolVisibility() {
    const bool isKafka = driverKind_ == quesail::DatabaseKind::Kafka;
    const bool isRabbit = driverKind_ == quesail::DatabaseKind::RabbitMq;
    const bool isRocket = driverKind_ == quesail::DatabaseKind::RocketMq;
    const bool isNats = driverKind_ == quesail::DatabaseKind::Nats;

    if (vhostLabel_)
        vhostLabel_->setVisible(isRabbit);
    if (vhostSelect_)
        vhostSelect_->setVisible(isRabbit);
    if (createTopicBtn_)
        createTopicBtn_->setVisible(isKafka);

    if (kafkaMsgBar_)
        kafkaMsgBar_->setVisible(isKafka);
    if (rabbitMsgBar_)
        rabbitMsgBar_->setVisible(isRabbit);
    if (rocketMsgBar_)
        rocketMsgBar_->setVisible(isRocket);
    if (natsMsgBar_)
        natsMsgBar_->setVisible(isNats);

    if (pubPartitionLabel_)
        pubPartitionLabel_->setVisible(isKafka || isRocket);
    if (pubPartitionInput_)
        pubPartitionInput_->setVisible(isKafka || isRocket);
    if (pubBrokerLabel_)
        pubBrokerLabel_->setVisible(isRocket);
    if (pubBrokerInput_)
        pubBrokerInput_->setVisible(isRocket);
    if (pubTagLabel_)
        pubTagLabel_->setVisible(isRocket);
    if (pubTagInput_)
        pubTagInput_->setVisible(isRocket);

    if (pubRoutingKeyLabel_)
        pubRoutingKeyLabel_->setVisible(isRabbit);
    if (pubRoutingKeyInput_)
        pubRoutingKeyInput_->setVisible(isRabbit);
    if (pubPersistentCheck_)
        pubPersistentCheck_->setVisible(isRabbit);

    if (pubSubjectLabel_)
        pubSubjectLabel_->setVisible(isNats);
    if (pubSubjectInput_)
        pubSubjectInput_->setVisible(isNats);
    if (pubMsgIdLabel_)
        pubMsgIdLabel_->setVisible(isNats);
    if (pubMsgIdInput_)
        pubMsgIdInput_->setVisible(isNats);
}

void MqWorkbenchPane::enqueueTask(TaskKind kind,
                                  const QJsonObject &command,
                                  const QString &commandText,
                                  const QString &targetName,
                                  const QString &secondaryName,
                                  bool writes,
                                  bool refreshesCatalog,
                                  int batchIndex,
                                  int batchTotal) {
    queue_.enqueue({kind, command, commandText, targetName, secondaryName,
                    writes, refreshesCatalog, requestGeneration_, batchIndex, batchTotal});
    pumpQueue();
}

void MqWorkbenchPane::enqueueValidated(TaskKind kind,
                                      const quesail::MqValidatedCommand &cmd,
                                      const QString &targetName,
                                      const QString &secondaryName,
                                      bool refreshesCatalog,
                                      int batchIndex,
                                      int batchTotal) {
    if (!cmd.valid) {
        if (statusLabel_)
            statusLabel_->setText(cmd.error);
        return;
    }
    enqueueTask(kind, cmd.command, cmd.commandText, targetName, secondaryName,
                cmd.writes, refreshesCatalog, batchIndex, batchTotal);
}

void MqWorkbenchPane::pumpQueue() {
    if (activeTask_ || queue_.isEmpty() || !service_) {
        updateControls();
        return;
    }
    auto profile = resolveProfile_ ? resolveProfile_() : std::nullopt;
    if (!profile) {
        queue_.clear();
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("无法解析连接配置，请重新连接")));
        updateControls();
        return;
    }

    const auto task = queue_.dequeue();
    if (task.generation != requestGeneration_) {
        pumpQueue();
        return;
    }
    profile->readOnly |= readOnly_;

    quesail::QueryExecutionOptions options;
    options.sessionId = sessionId_;
    quesail::QueryLimits limits;
    limits.maxRows = quesail::kMaxMqMessages;
    limits.maxCellBytes = 256 * 1024;
    limits.maxBytes = 8 * 1024 * 1024;

    if (!service_->run(*profile, task.commandText, limits, options)) {
        queue_.prepend(task);
        if (pumpRetryCount_ < 30) {
            ++pumpRetryCount_;
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("服务通道正忙，等待重试")));
            QTimer::singleShot(60, this, &MqWorkbenchPane::pumpQueue);
        } else {
            queue_.clear();
            pumpRetryCount_ = 0;
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("服务通道持续繁忙，请稍后手动刷新")));
        }
        updateControls();
        return;
    }
    pumpRetryCount_ = 0;
    activeTask_ = task;
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("正在执行消息队列请求")));
    updateControls();
}

void MqWorkbenchPane::handleOutcome(const quesail::QueryOutcome &outcome) {
    if (outcome.sessionId != sessionId_ || !activeTask_)
        return;
    const auto task = *activeTask_;
    activeTask_.reset();

    if (task.generation != requestGeneration_) {
        pumpQueue();
        return;
    }

    if (outcome.result.cancelled || !outcome.result.error.isEmpty()) {
        if (task.kind == TaskKind::PublishMessage) {
            ++batchFailed_;
            if (pubResultStatusLabel_) {
                pubResultStatusLabel_->setText(
                    quesail::trText(QStringLiteral("发送失败（成功 %1 / 失败 %2）"))
                        .arg(batchSucceeded_)
                        .arg(batchFailed_));
            }
            if (pubResultEditor_) {
                const QString line = outcome.result.error.isEmpty()
                    ? quesail::trText(QStringLiteral("已取消"))
                    : outcome.result.error;
                pubResultEditor_->setPlainText(line);
            }
        }
        if (statusLabel_) {
            statusLabel_->setText(outcome.result.cancelled
                ? quesail::trText(QStringLiteral("操作已取消"))
                : outcome.result.error);
        }
        pumpQueue();
        return;
    }

    const auto &res = outcome.result;
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("就绪 · 耗时 %1 ms")).arg(res.elapsedMs));

    switch (task.kind) {
    case TaskKind::ClusterStatus: {
        nodes_ = quesail::parseMqStatusResult(driverKind_, res);
        renderNodesTable();
        if (cardNodesValue_)
            cardNodesValue_->setText(QString::number(nodes_.size()));
        if (driverKind_ == quesail::DatabaseKind::RocketMq &&
            rocketBrokerInput_ && rocketBrokerInput_->text().trimmed().isEmpty() && !nodes_.isEmpty()) {
            rocketBrokerInput_->setText(nodes_.first().name);
            if (pubBrokerInput_ && pubBrokerInput_->text().trimmed().isEmpty())
                pubBrokerInput_->setText(nodes_.first().name);
        }
        break;
    }
    case TaskKind::ListVhosts: {
        if (vhostSelect_) {
            const QSignalBlocker blocker(vhostSelect_);
            vhostSelect_->clear();
            for (const auto &row : res.rows) {
                const QString vh = row.value(0).toString();
                if (!vh.isEmpty() && vhostSelect_->findData(vh) < 0)
                    vhostSelect_->addItem(vh, vh);
            }
            if (vhostSelect_->findData(activeVhost_) < 0)
                vhostSelect_->addItem(activeVhost_, activeVhost_);
            vhostSelect_->setCurrentText(activeVhost_);
        }
        break;
    }
    case TaskKind::ListTopicsOrQueues: {
        topics_ = quesail::parseMqTopicsOrQueuesResult(driverKind_, res, activeVhost_);
        std::sort(topics_.begin(), topics_.end(), [](const auto &a, const auto &b) {
            return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
        });
        if (cardTopicsValue_)
            cardTopicsValue_->setText(QString::number(topics_.size()));
        renderTopicsTable();

        const QString preservedMsgTarget = msgTargetSelect_ ? msgTargetSelect_->currentText().trimmed() : QString();
        const QString preservedPubTarget = pubTargetSelect_ ? pubTargetSelect_->currentText().trimmed() : QString();
        if (msgTargetSelect_) {
            const QSignalBlocker blocker(msgTargetSelect_);
            msgTargetSelect_->clear();
            for (const auto &t : std::as_const(topics_))
                msgTargetSelect_->addItem(t.name, t.name);
            const QString chosen = !pendingTarget_.isEmpty() ? pendingTarget_ : preservedMsgTarget;
            if (!chosen.isEmpty())
                msgTargetSelect_->setCurrentText(chosen);
        }
        if (pubTargetSelect_) {
            const QSignalBlocker blocker(pubTargetSelect_);
            pubTargetSelect_->clear();
            if (driverKind_ == quesail::DatabaseKind::RabbitMq)
                pubTargetSelect_->addItem(QStringLiteral("amq.default"), QStringLiteral("amq.default"));
            for (const auto &t : std::as_const(topics_)) {
                if (pubTargetSelect_->findText(t.name) < 0)
                    pubTargetSelect_->addItem(t.name, t.name);
            }
            const QString chosen = !pendingTarget_.isEmpty() ? pendingTarget_ : preservedPubTarget;
            if (!chosen.isEmpty())
                pubTargetSelect_->setCurrentText(chosen);
        }
        if (driverKind_ == quesail::DatabaseKind::RabbitMq) {
            lagRows_ = quesail::parseMqConsumerLagResult(driverKind_, activeVhost_, res);
            renderLagTable();
        }
        break;
    }
    case TaskKind::ListTopicPartitions: {
        if (driverKind_ == quesail::DatabaseKind::RocketMq && !res.rows.isEmpty()) {
            const QString broker = res.rows.first().value(0).toString();
            if (!broker.isEmpty()) {
                if (rocketBrokerInput_ && rocketBrokerInput_->text().trimmed().isEmpty())
                    rocketBrokerInput_->setText(broker);
                if (pubBrokerInput_ && pubBrokerInput_->text().trimmed().isEmpty())
                    pubBrokerInput_->setText(broker);
            }
        }
        break;
    }
    case TaskKind::CreateTopic: {
        if (task.refreshesCatalog && onCatalogMutated_)
            onCatalogMutated_();
        loadTopicsOrQueues();
        break;
    }
    case TaskKind::ListConsumerGroups: {
        groups_ = quesail::parseMqConsumerGroupsResult(driverKind_, res);
        if (cardGroupsValue_)
            cardGroupsValue_->setText(QString::number(groups_.size()));
        renderGroupsTable();
        if (groupSelect_) {
            const QString prev = groupSelect_->currentText().trimmed();
            const QSignalBlocker blocker(groupSelect_);
            groupSelect_->clear();
            for (const auto &g : std::as_const(groups_)) {
                if (groupSelect_->findText(g.group) < 0)
                    groupSelect_->addItem(g.group, g.group);
            }
            if (!prev.isEmpty())
                groupSelect_->setCurrentText(prev);
        }
        if (driverKind_ == quesail::DatabaseKind::Nats) {
            lagRows_ = quesail::parseMqConsumerLagResult(driverKind_, task.targetName, res);
            renderLagTable();
        } else if (!groups_.isEmpty()) {
            loadSelectedGroupLag();
        }
        break;
    }
    case TaskKind::LoadGroupLag: {
        lagRows_ = quesail::parseMqConsumerLagResult(driverKind_, task.targetName, res);
        renderLagTable();
        break;
    }
    case TaskKind::PreviewMessages: {
        auto parsed = quesail::parseMqMessagesResult(driverKind_, res, quesail::kMaxMqMessages);
        QVector<quesail::MqMessageRecord> postFiltered;
        postFiltered.reserve(parsed.messages.size());
        for (const auto &msg : std::as_const(parsed.messages)) {
            if (driverKind_ == quesail::DatabaseKind::Kafka && lastKafkaPreviewSpec_ &&
                lastKafkaPreviewSpec_->mode == quesail::MqKafkaPreviewMode::Timestamp) {
                const quesail::KafkaTimeWindow win{lastKafkaPreviewSpec_->startUtcMs, lastKafkaPreviewSpec_->endUtcMs};
                if (!quesail::kafkaTimestampInWindow(msg.timestampMs, win))
                    continue;
            }
            if (driverKind_ == quesail::DatabaseKind::RocketMq && !lastRocketMsgIdFilter_.isEmpty() &&
                msg.id.compare(lastRocketMsgIdFilter_, Qt::CaseInsensitive) != 0) {
                continue;
            }
            postFiltered.append(msg);
        }
        fetchedMessages_ = std::move(postFiltered);
        renderFilteredMessages();
        break;
    }
    case TaskKind::PublishMessage: {
        ++batchSucceeded_;
        QJsonArray rowsArr;
        for (const auto &row : res.rows) {
            QJsonObject obj;
            for (int c = 0; c < res.columns.size() && c < row.size(); ++c)
                obj.insert(res.columns.at(c), QJsonValue::fromVariant(row.at(c)));
            rowsArr.append(obj);
        }
        if (pubResultStatusLabel_) {
            pubResultStatusLabel_->setText(
                quesail::trText(QStringLiteral("已发送 %1/%2（失败 %3）"))
                    .arg(batchSucceeded_)
                    .arg(task.batchTotal)
                    .arg(batchFailed_));
        }
        if (pubResultEditor_) {
            const QJsonObject summary{
                {QStringLiteral("batchIndex"), task.batchIndex + 1},
                {QStringLiteral("batchTotal"), task.batchTotal},
                {QStringLiteral("affectedRows"), qint64(res.affectedRows)},
                {QStringLiteral("elapsedMs"), qint64(res.elapsedMs)},
                {QStringLiteral("receipts"), rowsArr}
            };
            pubResultEditor_->setPlainText(QString::fromUtf8(QJsonDocument(summary).toJson(QJsonDocument::Indented)));
        }
        break;
    }
    }

    pumpQueue();
}

void MqWorkbenchPane::loadOverview() {
    if (driverKind_ == quesail::DatabaseKind::Kafka) {
        enqueueValidated(TaskKind::ClusterStatus, quesail::buildKafkaStatusCommand());
        enqueueValidated(TaskKind::ListTopicsOrQueues, quesail::buildKafkaTopicsCommand());
        enqueueValidated(TaskKind::ListConsumerGroups, quesail::buildKafkaGroupsCommand());
    } else if (driverKind_ == quesail::DatabaseKind::RabbitMq) {
        enqueueValidated(TaskKind::ClusterStatus, quesail::buildRabbitMqOverviewCommand());
        enqueueValidated(TaskKind::ListVhosts, quesail::buildRabbitMqVhostsCommand());
        enqueueValidated(TaskKind::ListTopicsOrQueues, quesail::buildRabbitMqQueuesCommand(activeVhost_));
        enqueueValidated(TaskKind::ListConsumerGroups, quesail::buildRabbitMqConsumersCommand(activeVhost_));
    } else if (driverKind_ == quesail::DatabaseKind::RocketMq) {
        enqueueValidated(TaskKind::ClusterStatus, quesail::buildRocketMqStatusCommand());
        enqueueValidated(TaskKind::ListTopicsOrQueues, quesail::buildRocketMqTopicsCommand());
        enqueueValidated(TaskKind::ListConsumerGroups, quesail::buildRocketMqGroupsCommand());
    } else if (driverKind_ == quesail::DatabaseKind::Nats) {
        enqueueValidated(TaskKind::ClusterStatus, quesail::buildNatsInfoCommand());
        enqueueValidated(TaskKind::ListTopicsOrQueues, quesail::buildNatsStreamsCommand());
    }
}

void MqWorkbenchPane::loadVhosts() {
    if (driverKind_ == quesail::DatabaseKind::RabbitMq)
        enqueueValidated(TaskKind::ListVhosts, quesail::buildRabbitMqVhostsCommand());
}

void MqWorkbenchPane::loadTopicsOrQueues() {
    if (driverKind_ == quesail::DatabaseKind::Kafka)
        enqueueValidated(TaskKind::ListTopicsOrQueues, quesail::buildKafkaTopicsCommand());
    else if (driverKind_ == quesail::DatabaseKind::RabbitMq)
        enqueueValidated(TaskKind::ListTopicsOrQueues, quesail::buildRabbitMqQueuesCommand(activeVhost_));
    else if (driverKind_ == quesail::DatabaseKind::RocketMq)
        enqueueValidated(TaskKind::ListTopicsOrQueues, quesail::buildRocketMqTopicsCommand());
    else if (driverKind_ == quesail::DatabaseKind::Nats)
        enqueueValidated(TaskKind::ListTopicsOrQueues, quesail::buildNatsStreamsCommand());
}

void MqWorkbenchPane::renderNodesTable() {
    if (!nodesTable_)
        return;
    nodesTable_->setRowCount(0);
    for (const auto &node : std::as_const(nodes_)) {
        const int r = nodesTable_->rowCount();
        nodesTable_->insertRow(r);
        nodesTable_->setItem(r, 0, new QTableWidgetItem(node.id));
        nodesTable_->setItem(r, 1, new QTableWidgetItem(node.name));
        nodesTable_->setItem(r, 2, new QTableWidgetItem(node.cluster));
        nodesTable_->setItem(r, 3, new QTableWidgetItem(node.address));
        nodesTable_->setItem(r, 4, new QTableWidgetItem(node.detail));
    }
}

void MqWorkbenchPane::renderTopicsTable() {
    if (!topicsTable_)
        return;
    const QString filter = overviewFilterInput_ ? overviewFilterInput_->text().trimmed() : QString();
    topicsTable_->setRowCount(0);
    visibleTopicRows_.clear();

    for (int i = 0; i < topics_.size(); ++i) {
        const auto &t = topics_.at(i);
        if (!filter.isEmpty() &&
            !t.name.contains(filter, Qt::CaseInsensitive) &&
            !t.scope.contains(filter, Qt::CaseInsensitive) &&
            !t.state.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        visibleTopicRows_.append(i);
        const int r = topicsTable_->rowCount();
        topicsTable_->insertRow(r);
        if (driverKind_ == quesail::DatabaseKind::RabbitMq) {
            topicsTable_->setItem(r, 0, new QTableWidgetItem(t.name));
            topicsTable_->setItem(r, 1, new QTableWidgetItem(t.kind));
            topicsTable_->setItem(r, 2, new QTableWidgetItem(t.scope));
            topicsTable_->setItem(r, 3, new QTableWidgetItem(QString::number(t.readyMessages)));
            topicsTable_->setItem(r, 4, new QTableWidgetItem(QString::number(t.unackedMessages)));
            topicsTable_->setItem(r, 5, new QTableWidgetItem(QString::number(t.consumers)));
            topicsTable_->setItem(r, 6, new QTableWidgetItem(t.state));
        } else if (driverKind_ == quesail::DatabaseKind::Nats) {
            topicsTable_->setItem(r, 0, new QTableWidgetItem(t.name));
            topicsTable_->setItem(r, 1, new QTableWidgetItem(t.kind));
            topicsTable_->setItem(r, 2, new QTableWidgetItem(QString::number(t.readyMessages)));
            topicsTable_->setItem(r, 3, new QTableWidgetItem(t.rawDetail));
            topicsTable_->setItem(r, 4, new QTableWidgetItem(t.state));
        } else {
            topicsTable_->setItem(r, 0, new QTableWidgetItem(t.name));
            topicsTable_->setItem(r, 1, new QTableWidgetItem(t.kind));
            topicsTable_->setItem(r, 2, new QTableWidgetItem(QString::number(t.partitionsOrQueues)));
            topicsTable_->setItem(r, 3, new QTableWidgetItem(t.state));
            topicsTable_->setItem(r, 4, new QTableWidgetItem(t.rawDetail));
        }
    }
    updateControls();
}

std::optional<quesail::MqTopicQueueEntry> MqWorkbenchPane::selectedTopicEntry() const {
    if (!topicsTable_)
        return std::nullopt;
    const int row = topicsTable_->currentRow();
    if (row < 0 || row >= visibleTopicRows_.size())
        return std::nullopt;
    const int idx = visibleTopicRows_.at(row);
    if (idx < 0 || idx >= topics_.size())
        return std::nullopt;
    return topics_.at(idx);
}

void MqWorkbenchPane::selectTargetEverywhere(const QString &target) {
    const QString cleaned = target.trimmed();
    if (cleaned.isEmpty())
        return;
    pendingTarget_ = cleaned;
    if (msgTargetSelect_) {
        const QSignalBlocker blocker(msgTargetSelect_);
        if (msgTargetSelect_->findText(cleaned) < 0)
            msgTargetSelect_->addItem(cleaned, cleaned);
        msgTargetSelect_->setCurrentText(cleaned);
    }
    if (pubTargetSelect_) {
        const QSignalBlocker blocker(pubTargetSelect_);
        if (pubTargetSelect_->findText(cleaned) < 0)
            pubTargetSelect_->addItem(cleaned, cleaned);
        pubTargetSelect_->setCurrentText(cleaned);
    }
    if (driverKind_ == quesail::DatabaseKind::Nats && groupSelect_) {
        const QSignalBlocker blocker(groupSelect_);
        if (groupSelect_->findText(cleaned) < 0)
            groupSelect_->addItem(cleaned, cleaned);
        groupSelect_->setCurrentText(cleaned);
    }
    updateControls();
}

void MqWorkbenchPane::openCreateTopicDialog() {
    if (readOnly_ || driverKind_ != quesail::DatabaseKind::Kafka)
        return;

    Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("mqCreateTopicDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("新建 Kafka Topic")));
    dialog.resize(460, 290);

    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *nameInput = new TextInput(&dialog);
    nameInput->setObjectName(QStringLiteral("mqCreateTopicNameInput"));
    nameInput->setPlaceholderText(quesail::trText(QStringLiteral("例如 orders.events")));
    form->addRow(quesail::trText(QStringLiteral("Topic 名称")), nameInput);

    auto *partInput = new NumberInput(&dialog);
    partInput->setObjectName(QStringLiteral("mqCreateTopicPartitionsInput"));
    partInput->setRange(1, 10000);
    partInput->setValue(3);
    form->addRow(quesail::trText(QStringLiteral("分区数")), partInput);

    auto *rfInput = new NumberInput(&dialog);
    rfInput->setObjectName(QStringLiteral("mqCreateTopicRfInput"));
    rfInput->setRange(-1, 100);
    rfInput->setValue(1);
    form->addRow(quesail::trText(QStringLiteral("副本因子")), rfInput);

    auto *cfgInput = new MultiLineInput(&dialog);
    cfgInput->setObjectName(QStringLiteral("mqCreateTopicConfigsInput"));
    cfgInput->setPlaceholderText(quesail::trText(QStringLiteral("可选配置（每行 key=value），例如 retention.ms=604800000")));
    cfgInput->setMaximumHeight(90);
    form->addRow(quesail::trText(QStringLiteral("主题配置")), cfgInput);
    layout->addLayout(form);

    auto *buttons = new FormButtons(&dialog);
    buttons->button(QDialogButtonBox::Save)->setText(quesail::trText(QStringLiteral("创建")));
    layout->addWidget(buttons);

    quesail::MqValidatedCommand validated;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        quesail::MqKafkaCreateTopicSpec spec;
        spec.topic = nameInput->text().trimmed();
        spec.partitions = partInput->value();
        spec.replicationFactor = rfInput->value();
        spec.configsText = cfgInput->toPlainText();
        validated = quesail::buildKafkaCreateTopicCommand(readOnly_, spec);
        if (!validated.valid) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("参数无效")), validated.error);
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted || !validated.valid)
        return;

    pendingTarget_ = nameInput->text().trimmed();
    enqueueValidated(TaskKind::CreateTopic, validated, pendingTarget_, QString(), true);
}

void MqWorkbenchPane::showTopicsContextMenu(const QPoint &pos) {
    if (!topicsTable_)
        return;
    if (const auto idx = topicsTable_->indexAt(pos); idx.isValid()) {
        topicsTable_->setCurrentCell(idx.row(), idx.column());
        topicsTable_->selectRow(idx.row());
    }
    const auto entry = selectedTopicEntry();
    const bool hasEntry = entry.has_value();

    ContextMenu menu(this);
    menu.setObjectName(QStringLiteral("mqTopicsContextMenu"));
    if (hasEntry) {
        const QString targetName = entry->name;
        addIconAction(menu, Icon::Search, QStringLiteral("浏览消息"), this, [this, targetName] {
            openSection(QStringLiteral("messages"), targetName);
        });
        addIconAction(menu, Icon::Users, QStringLiteral("查看消费组"), this, [this, targetName] {
            openSection(QStringLiteral("groups"), targetName);
        });
        addIconAction(menu, Icon::Message, QStringLiteral("发送测试消息"), this, [this, targetName] {
            openSection(QStringLiteral("publish"), targetName);
        });
        menu.addSeparator();
        addIconAction(menu, Icon::Copy, QStringLiteral("复制名称"), this, [this, targetName] {
            if (auto *clip = QApplication::clipboard())
                clip->setText(targetName);
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("已复制名称：%1")).arg(targetName));
        });
        addIconAction(menu, Icon::Sequence, QStringLiteral("数据生成"), this, [this, targetName] {
            emit generateDataRequested(targetName);
        });
        menu.addSeparator();
    }
    if (driverKind_ == quesail::DatabaseKind::Kafka) {
        addIconAction(menu, Icon::Add, QStringLiteral("新建 Topic"), this, &MqWorkbenchPane::openCreateTopicDialog)
            ->setEnabled(!readOnly_);
    }
    addIconAction(menu, Icon::Network, QStringLiteral("拓扑与死信工具"), this, [this] {
        openMqExtendedToolsMenu(this, topicsTable_, driverKind_, activeVhost_, currentTarget(), readOnly_, openQueryDraft_);
    });
    addIconAction(menu, Icon::Refresh, QStringLiteral("刷新"), this, &MqWorkbenchPane::loadOverview);
    menu.execAt(topicsTable_->viewport()->mapToGlobal(pos), topicsTable_);
}

void MqWorkbenchPane::fetchMessages() {
    const QString target = msgTargetSelect_ ? msgTargetSelect_->currentText().trimmed() : QString();
    const int count = msgCountInput_ ? qBound(1, msgCountInput_->value(), quesail::kMaxMqMessages) : 20;

    quesail::MqValidatedCommand cmd;
    lastKafkaPreviewSpec_.reset();
    lastRocketMsgIdFilter_.clear();

    if (driverKind_ == quesail::DatabaseKind::Kafka) {
        quesail::MqKafkaPreviewSpec spec;
        spec.topic = target;
        spec.partition = kafkaPartitionInput_ ? kafkaPartitionInput_->value() : 0;
        const QString modeKey = kafkaOffsetModeSelect_ ? kafkaOffsetModeSelect_->currentData().toString() : QStringLiteral("earliest");
        if (modeKey == QLatin1String("offset")) {
            spec.mode = quesail::MqKafkaPreviewMode::Offset;
            bool ok = false;
            spec.offset = kafkaOffsetInput_ ? kafkaOffsetInput_->text().trimmed().toLongLong(&ok) : -1;
            if (!ok || spec.offset < 0) {
                if (statusLabel_)
                    statusLabel_->setText(quesail::trText(QStringLiteral("Kafka 位点必须是非负整数。")));
                return;
            }
        } else if (modeKey == QLatin1String("latest")) {
            spec.mode = quesail::MqKafkaPreviewMode::Latest;
        } else if (modeKey == QLatin1String("timestamp")) {
            spec.mode = quesail::MqKafkaPreviewMode::Timestamp;
            spec.startUtcMs = kafkaStartTsInput_ ? parseOptionalTimestampMs(kafkaStartTsInput_->text()) : std::nullopt;
            spec.endUtcMs = kafkaEndTsInput_ ? parseOptionalTimestampMs(kafkaEndTsInput_->text()) : std::nullopt;
        } else {
            spec.mode = quesail::MqKafkaPreviewMode::Earliest;
        }
        spec.seconds = kafkaSecondsInput_ ? kafkaSecondsInput_->value() : 5;
        spec.key = kafkaKeyInput_ ? kafkaKeyInput_->text() : QString();
        cmd = quesail::buildKafkaPreviewCommand(spec);
        lastKafkaPreviewSpec_ = spec;
    } else if (driverKind_ == quesail::DatabaseKind::RabbitMq) {
        quesail::MqRabbitMqPreviewSpec spec;
        spec.vhost = activeVhost_;
        spec.queue = target;
        spec.count = count;
        const QString ackKey = rabbitAckModeSelect_ ? rabbitAckModeSelect_->currentData().toString() : QStringLiteral("ack_requeue_true");
        spec.ackMode = quesail::parseRabbitMqAckMode(ackKey);
        spec.routingKey = rabbitKeyInput_ ? rabbitKeyInput_->text().trimmed() : QString();
        cmd = quesail::buildRabbitMqPreviewCommand(readOnly_, spec);
    } else if (driverKind_ == quesail::DatabaseKind::RocketMq) {
        quesail::MqRocketMqPreviewSpec spec;
        spec.topic = target;
        spec.broker = rocketBrokerInput_ ? rocketBrokerInput_->text().trimmed() : QString();
        spec.queue = rocketQueueInput_ ? rocketQueueInput_->value() : 0;
        spec.count = count;
        const QString modeKey = rocketQueryModeSelect_ ? rocketQueryModeSelect_->currentData().toString() : QStringLiteral("offset");
        const QString qVal = rocketQueryInput_ ? rocketQueryInput_->text().trimmed() : QString();
        if (modeKey == QLatin1String("key")) {
            spec.mode = quesail::RocketMqMessageQueryMode::ByKey;
            spec.key = qVal;
        } else if (modeKey == QLatin1String("msgid")) {
            spec.mode = quesail::RocketMqMessageQueryMode::ByMsgId;
            spec.msgId = qVal;
            spec.offsetOrEarliest = QStringLiteral("earliest");
            lastRocketMsgIdFilter_ = qVal;
        } else {
            spec.mode = quesail::RocketMqMessageQueryMode::QueueOffset;
            spec.offsetOrEarliest = qVal.isEmpty() ? QStringLiteral("earliest") : qVal;
        }
        cmd = quesail::buildRocketMqPreviewCommand(spec);
    } else if (driverKind_ == quesail::DatabaseKind::Nats) {
        quesail::MqNatsPreviewSpec spec;
        spec.stream = target;
        spec.subject = natsSubjectInput_ ? natsSubjectInput_->text().trimmed() : QString();
        spec.count = count;
        if (natsSeqInput_ && !natsSeqInput_->text().trimmed().isEmpty()) {
            bool ok = false;
            spec.sequence = natsSeqInput_->text().trimmed().toULongLong(&ok);
            if (!ok || spec.sequence == 0) {
                if (statusLabel_)
                    statusLabel_->setText(quesail::trText(QStringLiteral("NATS 起始序号必须是正整数。")));
                return;
            }
        }
        cmd = quesail::buildNatsPreviewCommand(spec);
    }

    if (!cmd.valid) {
        if (statusLabel_)
            statusLabel_->setText(cmd.error);
        return;
    }
    enqueueValidated(TaskKind::PreviewMessages, cmd, target);
}

void MqWorkbenchPane::renderFilteredMessages() {
    if (!messagesTable_)
        return;
    const QString query = msgFilterInput_ ? msgFilterInput_->text() : QString();
    const bool caseSensitive = msgFilterCaseCheck_ && msgFilterCaseCheck_->isChecked();

    if (driverKind_ == quesail::DatabaseKind::Kafka && !query.trimmed().isEmpty()) {
        // Also exercise Kafka-specific bounded filter when filtering Kafka key/body.
        QVector<quesail::KafkaMessageRecord> kafkaRows;
        kafkaRows.reserve(fetchedMessages_.size());
        for (const auto &m : std::as_const(fetchedMessages_)) {
            quesail::KafkaMessageRecord rec;
            rec.partition = m.partitionOrQueue.mid(1).toInt();
            rec.offset = m.offsetOrSeq;
            rec.timestampUtcMs = m.timestampMs;
            rec.key = m.key;
            rec.value = m.bodyText;
            kafkaRows.append(std::move(rec));
        }
        quesail::KafkaMessageFilterOptions opts;
        opts.query = query;
        opts.caseSensitive = caseSensitive;
        opts.maxResults = quesail::kMaxMqMessages;
        const auto filteredKafka = quesail::filterKafkaMessages(kafkaRows, opts);
        Q_UNUSED(filteredKafka);
    }

    visibleMessages_ = quesail::filterMqMessages(fetchedMessages_, query, true, true, true, caseSensitive);

    messagesTable_->setRowCount(0);
    for (int i = 0; i < visibleMessages_.size(); ++i) {
        const auto &m = visibleMessages_.at(i);
        const int r = messagesTable_->rowCount();
        messagesTable_->insertRow(r);
        messagesTable_->setItem(r, 0, new QTableWidgetItem(QString::number(i + 1)));
        messagesTable_->setItem(r, 1, new QTableWidgetItem(m.partitionOrQueue));
        messagesTable_->setItem(r, 2, new QTableWidgetItem(QString::number(m.offsetOrSeq)));
        messagesTable_->setItem(r, 3, new QTableWidgetItem(m.timestampText));
        messagesTable_->setItem(r, 4, new QTableWidgetItem(m.key.isEmpty() ? m.id : m.key));
        const QString preview = m.bodyText.simplified().left(140);
        messagesTable_->setItem(r, 5, new QTableWidgetItem(preview));
    }

    if (msgMatchLabel_) {
        msgMatchLabel_->setText(quesail::trText(QStringLiteral("%1 / %2 条消息"))
                                    .arg(visibleMessages_.size())
                                    .arg(fetchedMessages_.size()));
    }
    if (!visibleMessages_.isEmpty())
        messagesTable_->selectRow(0);
    else
        showSelectedMessageInspector();
    updateControls();
}

void MqWorkbenchPane::showSelectedMessageInspector() {
    if (!messagesTable_)
        return;
    const int row = messagesTable_->currentRow();
    if (row < 0 || row >= visibleMessages_.size()) {
        if (msgMetaLabel_)
            msgMetaLabel_->setText(quesail::trText(QStringLiteral("选择一条消息以查看 Key、Headers 与 JSON Body")));
        if (msgBodyEditor_)
            msgBodyEditor_->clear();
        if (msgHeadersEditor_)
            msgHeadersEditor_->clear();
        if (msgKeyEditor_)
            msgKeyEditor_->clear();
        return;
    }

    const auto &m = visibleMessages_.at(row);
    if (msgMetaLabel_) {
        msgMetaLabel_->setText(
            quesail::trText(QStringLiteral("分区/路由：%1 · 位点/序号：%2 · 大小：%3 B · 时间：%4"))
                .arg(m.partitionOrQueue.isEmpty() ? QStringLiteral("-") : m.partitionOrQueue)
                .arg(m.offsetOrSeq)
                .arg(m.bodyBytes)
                .arg(m.timestampText.isEmpty() ? QStringLiteral("-") : m.timestampText));
    }
    if (msgBodyEditor_)
        msgBodyEditor_->setPlainText(m.prettyBodyText);
    if (msgHeadersEditor_)
        msgHeadersEditor_->setPlainText(m.headersText.isEmpty() ? QStringLiteral("{}") : m.headersText);
    if (msgKeyEditor_)
        msgKeyEditor_->setPlainText(m.key.isEmpty() ? m.id : m.key);
}

void MqWorkbenchPane::exportMessagesJson() {
    if (visibleMessages_.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出消息 JSON")),
        QStringLiteral("mq-messages.json"),
        quesail::trText(QStringLiteral("JSON 文件 (*.json)")));
    if (path.isEmpty())
        return;

    QJsonArray arr;
    for (const auto &m : std::as_const(visibleMessages_)) {
        arr.append(QJsonObject{
            {QStringLiteral("id"), m.id},
            {QStringLiteral("partitionOrQueue"), m.partitionOrQueue},
            {QStringLiteral("offsetOrSeq"), m.offsetOrSeq},
            {QStringLiteral("timestamp"), m.timestampText},
            {QStringLiteral("key"), m.key},
            {QStringLiteral("subjectOrRoutingKey"), m.subjectOrRoutingKey},
            {QStringLiteral("headers"), m.headersJson},
            {QStringLiteral("body"), m.bodyText}
        });
    }
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已导出 %1 条消息到 %2")).arg(arr.size()).arg(path));
    }
}

void MqWorkbenchPane::loadGroupsSection() {
    if (driverKind_ == quesail::DatabaseKind::Kafka) {
        enqueueValidated(TaskKind::ListConsumerGroups, quesail::buildKafkaGroupsCommand());
    } else if (driverKind_ == quesail::DatabaseKind::RabbitMq) {
        enqueueValidated(TaskKind::ListConsumerGroups, quesail::buildRabbitMqConsumersCommand(activeVhost_));
        enqueueValidated(TaskKind::ListTopicsOrQueues, quesail::buildRabbitMqQueuesCommand(activeVhost_));
    } else if (driverKind_ == quesail::DatabaseKind::RocketMq) {
        enqueueValidated(TaskKind::ListConsumerGroups, quesail::buildRocketMqGroupsCommand());
    } else if (driverKind_ == quesail::DatabaseKind::Nats) {
        QString stream = groupSelect_ ? groupSelect_->currentText().trimmed() : QString();
        if (stream.isEmpty() && !topics_.isEmpty())
            stream = topics_.first().name;
        if (!stream.isEmpty())
            enqueueValidated(TaskKind::ListConsumerGroups, quesail::buildNatsConsumersCommand(stream), stream);
    }
}

void MqWorkbenchPane::loadSelectedGroupLag() {
    const QString group = groupSelect_ ? groupSelect_->currentText().trimmed() : QString();
    if (group.isEmpty())
        return;
    if (driverKind_ == quesail::DatabaseKind::Kafka) {
        enqueueValidated(TaskKind::LoadGroupLag, quesail::buildKafkaLagCommand(group), group);
    } else if (driverKind_ == quesail::DatabaseKind::RocketMq) {
        enqueueValidated(TaskKind::LoadGroupLag,
                         quesail::buildRocketMqOffsetsCommand(currentTarget(), group),
                         group);
    } else if (driverKind_ == quesail::DatabaseKind::Nats) {
        enqueueValidated(TaskKind::ListConsumerGroups, quesail::buildNatsConsumersCommand(group), group);
    }
}

void MqWorkbenchPane::renderGroupsTable() {
    if (!groupsTable_)
        return;
    const QString filter = groupFilterInput_ ? groupFilterInput_->text().trimmed() : QString();
    groupsTable_->setRowCount(0);
    for (const auto &g : std::as_const(groups_)) {
        if (!filter.isEmpty() &&
            !g.group.contains(filter, Qt::CaseInsensitive) &&
            !g.scope.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        const int r = groupsTable_->rowCount();
        groupsTable_->insertRow(r);
        groupsTable_->setItem(r, 0, new QTableWidgetItem(g.group));
        groupsTable_->setItem(r, 1, new QTableWidgetItem(g.scope));
        groupsTable_->setItem(r, 2, new QTableWidgetItem(g.state));
    }
}

void MqWorkbenchPane::renderLagTable() {
    if (!lagTable_)
        return;
    const QString filter = groupFilterInput_ ? groupFilterInput_->text().trimmed() : QString();
    const qint64 threshold = lagThresholdInput_ ? qMax(1, lagThresholdInput_->value()) : quesail::kDefaultMqLagWarningThreshold;
    const auto &colors = quesail::activeThemeSpec().colors;

    lagTable_->setRowCount(0);
    QVector<quesail::MqConsumerLagRow> visibleLag;
    for (const auto &row : std::as_const(lagRows_)) {
        if (!filter.isEmpty() &&
            !row.topicOrQueue.contains(filter, Qt::CaseInsensitive) &&
            !row.group.contains(filter, Qt::CaseInsensitive) &&
            !row.leaderOrNode.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        visibleLag.append(row);
        const int r = lagTable_->rowCount();
        lagTable_->insertRow(r);
        lagTable_->setItem(r, 0, new QTableWidgetItem(row.topicOrQueue));
        lagTable_->setItem(r, 1, new QTableWidgetItem(QString::number(row.partitionOrQueueId)));
        lagTable_->setItem(r, 2, new QTableWidgetItem(row.leaderOrNode));
        lagTable_->setItem(r, 3, new QTableWidgetItem(QString::number(row.committedOffset)));
        lagTable_->setItem(r, 4, new QTableWidgetItem(QString::number(row.endOffset)));
        auto *lagItem = new QTableWidgetItem(QString::number(row.lag));
        if (row.lag >= threshold) {
            lagItem->setForeground(QColor(colors.danger));
            lagItem->setBackground(QColor(colors.badgeProdBg));
        }
        lagTable_->setItem(r, 5, lagItem);
    }

    const auto summary = quesail::summarizeMqLag(visibleLag, threshold);
    currentLagHighWarning_ = summary.highLagWarning;
    if (cardLagValue_)
        cardLagValue_->setText(QString::number(summary.totalLag));
    updateLagSummaryBadge();
}

void MqWorkbenchPane::updateLagSummaryBadge() {
    if (!lagWarningBadge_)
        return;
    const qint64 threshold = lagThresholdInput_ ? qMax(1, lagThresholdInput_->value()) : quesail::kDefaultMqLagWarningThreshold;
    const auto summary = quesail::summarizeMqLag(lagRows_, threshold);
    currentLagHighWarning_ = summary.highLagWarning;
    if (summary.highLagWarning) {
        lagWarningBadge_->setText(
            quesail::trText(QStringLiteral("高积压告警：%1 项超阈值（总积压 %2）"))
                .arg(summary.highLagRows)
                .arg(summary.totalLag));
    } else {
        lagWarningBadge_->setText(
            quesail::trText(QStringLiteral("积压正常：总计 %1"))
                .arg(summary.totalLag));
    }
    const auto &c = quesail::activeThemeSpec().colors;
    const QString bg = summary.highLagWarning ? c.badgeProdBg : c.badgeDevBg;
    const QString fg = summary.highLagWarning ? c.badgeProdFg : c.badgeDevFg;
    const QString border = summary.highLagWarning ? c.danger : c.success;
    lagWarningBadge_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; border-radius:4px; padding:2px 8px; font-weight:600; }")
            .arg(bg, fg, border));
}

void MqWorkbenchPane::copySelectedGroupDetails() {
    QJsonArray lagArr;
    for (const auto &row : std::as_const(lagRows_)) {
        lagArr.append(QJsonObject{
            {QStringLiteral("group"), row.group},
            {QStringLiteral("topicOrQueue"), row.topicOrQueue},
            {QStringLiteral("partitionOrQueueId"), row.partitionOrQueueId},
            {QStringLiteral("leaderOrNode"), row.leaderOrNode},
            {QStringLiteral("committedOffset"), row.committedOffset},
            {QStringLiteral("endOffset"), row.endOffset},
            {QStringLiteral("lag"), row.lag}
        });
    }
    const QString text = QString::fromUtf8(QJsonDocument(lagArr).toJson(QJsonDocument::Indented));
    if (auto *clip = QApplication::clipboard())
        clip->setText(text);
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制消费组积压详情")));
}

void MqWorkbenchPane::publishMessages() {
    if (readOnly_) {
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("当前为只读连接，禁止发送消息。")));
        return;
    }

    const int batchCount = pubBatchCountInput_ ? pubBatchCountInput_->value() : 1;
    QString batchErr;
    if (!quesail::validateMqBatchCount(batchCount, &batchErr)) {
        if (statusLabel_)
            statusLabel_->setText(batchErr);
        return;
    }

    const QString target = pubTargetSelect_ ? pubTargetSelect_->currentText().trimmed() : QString();
    const QString key = pubKeyInput_ ? pubKeyInput_->text() : QString();
    const QString headers = pubHeadersEditor_ ? pubHeadersEditor_->toPlainText() : QString();
    const QString payload = pubPayloadEditor_ ? pubPayloadEditor_->toPlainText() : QString();

    quesail::MqValidatedCommand cmd;
    if (driverKind_ == quesail::DatabaseKind::Kafka) {
        quesail::MqKafkaPublishSpec spec;
        spec.topic = target;
        spec.partition = pubPartitionInput_ ? pubPartitionInput_->value() : -1;
        spec.key = key;
        spec.headersJson = headers;
        spec.payload = payload;
        cmd = quesail::buildKafkaPublishCommand(readOnly_, spec);
    } else if (driverKind_ == quesail::DatabaseKind::RabbitMq) {
        quesail::MqRabbitMqPublishSpec spec;
        spec.vhost = activeVhost_;
        spec.exchange = target.isEmpty() ? QStringLiteral("amq.default") : target;
        spec.routingKey = pubRoutingKeyInput_ ? pubRoutingKeyInput_->text().trimmed() : key.trimmed();
        spec.headersJson = headers;
        spec.payload = payload;
        spec.persistent = pubPersistentCheck_ ? pubPersistentCheck_->isChecked() : true;
        cmd = quesail::buildRabbitMqPublishCommand(readOnly_, spec);
    } else if (driverKind_ == quesail::DatabaseKind::RocketMq) {
        quesail::MqRocketMqPublishSpec spec;
        spec.topic = target;
        spec.broker = pubBrokerInput_ ? pubBrokerInput_->text().trimmed() : QString();
        spec.queue = pubPartitionInput_ ? qMax(0, pubPartitionInput_->value()) : 0;
        spec.tag = pubTagInput_ ? pubTagInput_->text().trimmed() : QString();
        spec.key = key.trimmed();
        spec.payload = payload;
        cmd = quesail::buildRocketMqPublishCommand(readOnly_, spec);
    } else if (driverKind_ == quesail::DatabaseKind::Nats) {
        quesail::MqNatsPublishSpec spec;
        spec.stream = target;
        spec.subject = pubSubjectInput_ ? pubSubjectInput_->text().trimmed() : QString();
        spec.messageId = pubMsgIdInput_ ? pubMsgIdInput_->text().trimmed() : QString();
        spec.headersJson = headers;
        spec.payload = payload;
        cmd = quesail::buildNatsPublishCommand(readOnly_, spec);
    }

    if (!cmd.valid) {
        if (statusLabel_)
            statusLabel_->setText(cmd.error);
        if (pubResultStatusLabel_)
            pubResultStatusLabel_->setText(cmd.error);
        return;
    }

    batchSucceeded_ = 0;
    batchFailed_ = 0;
    for (int i = 0; i < batchCount; ++i)
        enqueueValidated(TaskKind::PublishMessage, cmd, target, QString(), false, i, batchCount);
}

void MqWorkbenchPane::insertPublishTemplate(int index) {
    if (index < 0 || index >= publishTemplates_.size())
        return;
    const auto &tpl = publishTemplates_.at(index);
    if (pubHeadersEditor_)
        pubHeadersEditor_->setPlainText(tpl.headersJson);
    if (pubPayloadEditor_)
        pubPayloadEditor_->setPlainText(tpl.payloadJson);
}

void MqWorkbenchPane::formatPublishJsonEditors() {
    if (pubHeadersEditor_)
        pubHeadersEditor_->setPlainText(quesail::formatPrettyJsonOrRaw(pubHeadersEditor_->toPlainText()));
    if (pubPayloadEditor_)
        pubPayloadEditor_->setPlainText(quesail::formatPrettyJsonOrRaw(pubPayloadEditor_->toPlainText()));
}

void MqWorkbenchPane::openCurrentDraftInQueryTab() {
    if (!openQueryDraft_)
        return;
    const QString target = currentTarget();
    QJsonObject draft;
    if (driverKind_ == quesail::DatabaseKind::Kafka) {
        draft = QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("preview")},
            {QStringLiteral("topic"), target.isEmpty() ? QStringLiteral("my-topic") : target},
            {QStringLiteral("partition"), 0},
            {QStringLiteral("offset"), QStringLiteral("earliest")}
        };
    } else if (driverKind_ == quesail::DatabaseKind::RabbitMq) {
        draft = QJsonObject{
            {QStringLiteral("resource"), QStringLiteral("queues")},
            {QStringLiteral("vhost"), activeVhost_}
        };
    } else if (driverKind_ == quesail::DatabaseKind::RocketMq) {
        draft = QJsonObject{
            {QStringLiteral("op"), QStringLiteral("topics")}
        };
    } else if (driverKind_ == quesail::DatabaseKind::Nats) {
        draft = QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("streams")},
            {QStringLiteral("offset"), 0}
        };
    }
    openQueryDraft_(QString::fromUtf8(QJsonDocument(draft).toJson(QJsonDocument::Indented)));
}

void MqWorkbenchPane::refreshThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(
        QStringLiteral(
            "QFrame[mqStatCard=\"true\"] { background:%1; border:1px solid %2; border-radius:6px; }"
            "QLabel[mqCardTitle=\"true\"] { color:%3; font-size:12px; }"
            "QLabel[mqCardValue=\"true\"] { color:%4; }"
            "QLabel#mqProtocolBadge { background:%5; color:%6; border:1px solid %7; border-radius:4px; padding:2px 8px; font-weight:600; }"
            "QLabel#mqReadOnlyBadge { background:%8; color:%9; border:1px solid %2; border-radius:4px; padding:2px 8px; font-weight:600; }"
            "QLabel#mqWorkbenchStatus, QLabel#mqKafkaPreviewHint, QLabel#mqMsgMatchLabel, QLabel#mqPubResultStatus { color:%3; }")
            .arg(c.bgSurface, c.borderSubtle, c.textSecondary, c.textPrimary,
                 c.accentSoft, c.accentText, c.accentBorder, c.badgeProdBg, c.badgeProdFg));
    updateLagSummaryBadge();
    renderLagTable();
}

void MqWorkbenchPane::updateControls() {
    auto setEnabledIf = [](QWidget *w, bool on) {
        if (w)
            w->setEnabled(on);
    };
    const bool busy = activeTask_.has_value();

    setEnabledIf(createTopicBtn_, !readOnly_ && driverKind_ == quesail::DatabaseKind::Kafka);
    setEnabledIf(overviewRefreshBtn_, !busy);

    const bool kafkaOffsetMode = kafkaOffsetModeSelect_ &&
        kafkaOffsetModeSelect_->currentData().toString() == QLatin1String("offset");
    const bool kafkaLatestOrTs = kafkaOffsetModeSelect_ &&
        (kafkaOffsetModeSelect_->currentData().toString() == QLatin1String("latest") ||
         kafkaOffsetModeSelect_->currentData().toString() == QLatin1String("timestamp"));
    const bool kafkaTsMode = kafkaOffsetModeSelect_ &&
        kafkaOffsetModeSelect_->currentData().toString() == QLatin1String("timestamp");
    setEnabledIf(kafkaOffsetInput_, kafkaOffsetMode);
    setEnabledIf(kafkaSecondsInput_, kafkaLatestOrTs);
    setEnabledIf(kafkaStartTsInput_, kafkaTsMode);
    setEnabledIf(kafkaEndTsInput_, kafkaTsMode);

    if (rabbitAckModeSelect_) {
        if (auto *model = qobject_cast<QStandardItemModel *>(rabbitAckModeSelect_->model())) {
            for (int i = 0; i < rabbitAckModeSelect_->count(); ++i) {
                const bool destructive = rabbitAckModeSelect_->itemData(i).toString() == QLatin1String("ack_requeue_false");
                if (auto *item = model->item(i))
                    item->setEnabled(!readOnly_ || !destructive);
            }
        }
        if (readOnly_ && rabbitAckModeSelect_->currentData().toString() == QLatin1String("ack_requeue_false"))
            rabbitAckModeSelect_->setCurrentIndex(0);
    }

    setEnabledIf(msgFetchBtn_, !busy);
    setEnabledIf(msgExportBtn_, !visibleMessages_.isEmpty());
    setEnabledIf(groupsRefreshBtn_, !busy);
    setEnabledIf(groupsCopyBtn_, !lagRows_.isEmpty());

    setEnabledIf(pubSendBtn_, !readOnly_ && !busy);
    setEnabledIf(pubBatchCountInput_, !readOnly_);
    setEnabledIf(pubTemplateBtn_, !readOnly_);
    setEnabledIf(pubFormatBtn_, !readOnly_);
    if (pubHeadersEditor_)
        pubHeadersEditor_->setReadOnly(readOnly_);
    if (pubPayloadEditor_)
        pubPayloadEditor_->setReadOnly(readOnly_);
}

QString MqWorkbenchPane::currentTarget() const {
    if (tabs_) {
        const int idx = tabs_->currentIndex();
        if (idx == kTabMessages && msgTargetSelect_ && !msgTargetSelect_->currentText().trimmed().isEmpty())
            return msgTargetSelect_->currentText().trimmed();
        if (idx == kTabPublish && pubTargetSelect_ && !pubTargetSelect_->currentText().trimmed().isEmpty())
            return pubTargetSelect_->currentText().trimmed();
    }
    if (const auto entry = selectedTopicEntry())
        return entry->name;
    if (msgTargetSelect_ && !msgTargetSelect_->currentText().trimmed().isEmpty())
        return msgTargetSelect_->currentText().trimmed();
    if (pubTargetSelect_ && !pubTargetSelect_->currentText().trimmed().isEmpty())
        return pubTargetSelect_->currentText().trimmed();
    return pendingTarget_;
}

void MqWorkbenchPane::openSection(const QString &section, const QString &target) {
    int targetTab = kTabOverview;
    if (section == QLatin1String("messages")) targetTab = kTabMessages;
    else if (section == QLatin1String("groups")) targetTab = kTabGroups;
    else if (section == QLatin1String("publish")) targetTab = kTabPublish;

    if (!target.trimmed().isEmpty())
        selectTargetEverywhere(target.trimmed());

    if (tabs_) {
        tabLoadedMask_ |= (1 << targetTab);
        tabs_->setCurrentIndex(targetTab);
    }

    if (topics_.isEmpty() && targetTab == kTabOverview) {
        loadOverview();
        tabLoadedMask_ |= (1 << kTabOverview);
        return;
    }

    switch (targetTab) {
    case kTabOverview:
        loadOverview();
        break;
    case kTabMessages:
        if (driverKind_ == quesail::DatabaseKind::RocketMq && !target.trimmed().isEmpty()) {
            enqueueValidated(TaskKind::ListTopicPartitions,
                             quesail::buildRocketMqTopicQueuesCommand(target.trimmed()),
                             target.trimmed());
        }
        if (!target.trimmed().isEmpty() && driverKind_ != quesail::DatabaseKind::RocketMq)
            fetchMessages();
        break;
    case kTabGroups:
        loadGroupsSection();
        break;
    case kTabPublish:
        if (driverKind_ == quesail::DatabaseKind::RocketMq && !target.trimmed().isEmpty()) {
            enqueueValidated(TaskKind::ListTopicPartitions,
                             quesail::buildRocketMqTopicQueuesCommand(target.trimmed()),
                             target.trimmed());
        }
        break;
    default:
        break;
    }
}

QJsonObject MqWorkbenchPane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("mqWorkbench")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("driver"), quesail::databaseKindKey(driverKind_)},
        {QStringLiteral("activeTab"), tabs_ ? tabs_->currentIndex() : 0},
        {QStringLiteral("target"), currentTarget()},
        {QStringLiteral("vhost"), activeVhost_}
    };
}

void MqWorkbenchPane::restoreView(const QJsonObject &state) {
    const QString vhost = state.value(QStringLiteral("vhost")).toString().trimmed();
    if (!vhost.isEmpty() && driverKind_ == quesail::DatabaseKind::RabbitMq) {
        activeVhost_ = vhost;
        if (vhostSelect_) {
            const QSignalBlocker blocker(vhostSelect_);
            if (vhostSelect_->findText(vhost) < 0)
                vhostSelect_->addItem(vhost, vhost);
            vhostSelect_->setCurrentText(vhost);
        }
    }
    const QString target = state.value(QStringLiteral("target")).toString().trimmed();
    const int tab = tabs_ ? qBound(0, state.value(QStringLiteral("activeTab")).toInt(0), tabs_->count() - 1) : 0;
    const QStringList sections{
        QStringLiteral("overview"),
        QStringLiteral("messages"),
        QStringLiteral("groups"),
        QStringLiteral("publish")
    };
    openSection(sections.value(tab), target);
}

void MqWorkbenchPane::disconnect() {
    ++requestGeneration_;
    queue_.clear();
    activeTask_.reset();
    if (service_)
        service_->disconnectSession(profileId, database, sessionId_);
    updateControls();
}
