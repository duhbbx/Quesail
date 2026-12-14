#include "mq_ssh_tools_dialog.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QSet>
#include <QSplitter>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QTableView>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

using namespace quesail;
using namespace quesail::ui;

namespace {

void updateBadgeAppearance(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto p = themePalette(currentThemeMode());
    QString bg = p.bgSubtle;
    QString fg = p.textSecondary;
    QString border = p.border;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("test") || kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    badge->setText(text);
    badge->setProperty("badgeKind", kind);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:2px 9px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

QByteArray decodeInputPayload(const QString &rawInput, int modeIndex, QString &detectedFormat, QString &errorOut) {
    QString trimmed = rawInput.trimmed();
    if (trimmed.isEmpty()) {
        errorOut = QStringLiteral("请输入 Hex 或 Base64 编码的 Protobuf Wire 字节流");
        return {};
    }

    auto tryHex = [&](const QString &text, QByteArray &out) -> bool {
        QString cleaned = text;
        cleaned.remove(QRegularExpression(QStringLiteral("\\s+")));
        if (cleaned.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive))
            cleaned = cleaned.mid(2);
        cleaned.remove(QLatin1Char(':'));
        cleaned.remove(QLatin1Char('-'));
        if (cleaned.isEmpty() || (cleaned.size() % 2) != 0)
            return false;
        static const QRegularExpression hexRe(QStringLiteral("^[0-9A-Fa-f]+$"));
        if (!hexRe.match(cleaned).hasMatch())
            return false;
        out = QByteArray::fromHex(cleaned.toLatin1());
        return true;
    };

    auto tryBase64 = [&](const QString &text, QByteArray &out) -> bool {
        QString cleaned = text;
        cleaned.remove(QRegularExpression(QStringLiteral("\\s+")));
        const auto decoded = QByteArray::fromBase64Encoding(
            cleaned.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded)
            return false;
        out = decoded.decoded;
        return true;
    };

    QByteArray result;
    if (modeIndex == 1) { // Explicit Hex
        if (!tryHex(trimmed, result)) {
            errorOut = QStringLiteral("无效的 Hex 字节串（需为偶数长度的十六进制字符）");
            return {};
        }
        detectedFormat = QStringLiteral("Hex");
        return result;
    }
    if (modeIndex == 2) { // Explicit Base64
        if (!tryBase64(trimmed, result)) {
            errorOut = QStringLiteral("无效的 Base64 编码字符串");
            return {};
        }
        detectedFormat = QStringLiteral("Base64");
        return result;
    }

    // Auto-detect: prefer Hex if strictly hex characters & even length, otherwise Base64.
    if (tryHex(trimmed, result)) {
        detectedFormat = QStringLiteral("Hex");
        return result;
    }
    if (tryBase64(trimmed, result)) {
        detectedFormat = QStringLiteral("Base64");
        return result;
    }
    errorOut = QStringLiteral("无法识别输入编码，请切换为 Hex 或 Base64 并检查格式");
    return {};
}

} // namespace

MqSshToolsDialog::MqSshToolsDialog(QWidget *parent, int initialTab)
    : QDialog(parent) {
    setObjectName(QStringLiteral("mqSshToolsDialog"));
    setWindowTitle(QStringLiteral("MQ 与 SSH 高级诊断工具"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(920, 680);
    setMinimumSize(760, 560);
    applyTheme(this);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(12);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("mqSshToolsTabs"));
    tabs_->addTab(buildProtobufTab(), QStringLiteral("Protobuf 解码"));
    tabs_->addTab(buildMqTab(), QStringLiteral("MQ 位点与死信排障"));
    tabs_->addTab(buildSshTab(), QStringLiteral("SSH 命令板与直传"));
    if (initialTab >= 0 && initialTab < tabs_->count())
        tabs_->setCurrentIndex(initialTab);
    root->addWidget(tabs_, 1);

    auto *footer = new QHBoxLayout;
    footer->addStretch();
    closeButton_ = new PushButton(QStringLiteral("关闭"), this);
    closeButton_->setObjectName(QStringLiteral("mqSshToolsClose"));
    connect(closeButton_, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(closeButton_);
    root->addLayout(footer);
}

QWidget *MqSshToolsDialog::buildProtobufTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(10);

    const auto p = themePalette(currentThemeMode());

    auto *toolbar = new QHBoxLayout;
    toolbar->setSpacing(8);

    auto *encLabel = new QLabel(QStringLiteral("输入编码"), page);
    pbEncodingSelect_ = new Select(page);
    pbEncodingSelect_->setObjectName(QStringLiteral("pbEncodingSelect"));
    pbEncodingSelect_->addItem(QStringLiteral("自动识别"), 0);
    pbEncodingSelect_->addItem(QStringLiteral("Hex"), 1);
    pbEncodingSelect_->addItem(QStringLiteral("Base64"), 2);

    pbDecodeButton_ = new Button(QStringLiteral("解码"), QStringLiteral("pbDecodeBtn"), QuickActionIcon::Run, page);
    pbSampleButton_ = new Button(QStringLiteral("加载示例"), QStringLiteral("pbSampleBtn"), QuickActionIcon::Document, page);
    pbClearButton_ = new Button(QStringLiteral("清空"), QStringLiteral("pbClearBtn"), QuickActionIcon::Erase, page);
    pbCopyTreeButton_ = new Button(QStringLiteral("复制树形结果"), QStringLiteral("pbCopyTreeBtn"), QuickActionIcon::Copy, page);
    pbStatusBadge_ = makeBadgeLabel(QStringLiteral("待解码"), QStringLiteral("info"), page);
    pbStatusBadge_->setObjectName(QStringLiteral("pbStatusBadge"));

    toolbar->addWidget(encLabel);
    toolbar->addWidget(pbEncodingSelect_);
    toolbar->addWidget(pbDecodeButton_);
    toolbar->addWidget(pbSampleButton_);
    toolbar->addWidget(pbClearButton_);
    toolbar->addWidget(pbCopyTreeButton_);
    toolbar->addStretch();
    toolbar->addWidget(pbStatusBadge_);
    layout->addLayout(toolbar);

    auto *hint = new QLabel(
        QStringLiteral("无 .proto Schema 直接按 Wire Type 解码 Varint、Fixed32/64、UTF-8 字符串与嵌套消息，并限制最大递归深度。"),
        page);
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color:%1; background:transparent; border:0;").arg(p.textSecondary));
    layout->addWidget(hint);

    auto *splitter = new QSplitter(Qt::Vertical, page);

    pbInputEdit_ = new QPlainTextEdit(splitter);
    pbInputEdit_->setObjectName(QStringLiteral("pbInputEdit"));
    pbInputEdit_->setPlaceholderText(QStringLiteral("粘贴 Hex（如 08 2a 12 07 71 75 65 73 61 69 6c）或 Base64 字节流"));
    pbInputEdit_->setMaximumHeight(140);
    splitter->addWidget(pbInputEdit_);

    auto *resultSplit = new QSplitter(Qt::Horizontal, splitter);
    pbTree_ = new QTreeWidget(resultSplit);
    pbTree_->setObjectName(QStringLiteral("pbDecodedTree"));
    pbTree_->setColumnCount(3);
    pbTree_->setHeaderLabels({QStringLiteral("字段号"), QStringLiteral("Wire 类型"), QStringLiteral("解码预览")});
    pbTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    pbTree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    pbTree_->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    pbTree_->setAlternatingRowColors(true);
    resultSplit->addWidget(pbTree_);

    pbFormattedEdit_ = new QPlainTextEdit(resultSplit);
    pbFormattedEdit_->setObjectName(QStringLiteral("pbFormattedEdit"));
    pbFormattedEdit_->setReadOnly(true);
    pbFormattedEdit_->setPlaceholderText(QStringLiteral("缩进树形文本预览"));
    resultSplit->addWidget(pbFormattedEdit_);
    resultSplit->setStretchFactor(0, 3);
    resultSplit->setStretchFactor(1, 2);

    splitter->addWidget(resultSplit);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);

    connect(pbDecodeButton_, &QToolButton::clicked, this, &MqSshToolsDialog::decodeProtobufInput);
    connect(pbSampleButton_, &QToolButton::clicked, this, &MqSshToolsDialog::loadProtobufSample);
    connect(pbClearButton_, &QToolButton::clicked, this, &MqSshToolsDialog::clearProtobufInput);
    connect(pbCopyTreeButton_, &QToolButton::clicked, this, &MqSshToolsDialog::copyProtobufTreeText);

    return page;
}

QWidget *MqSshToolsDialog::buildMqTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(10);

    auto *formCard = new QFrame(page);
    formCard->setObjectName(QStringLiteral("mqFormCard"));
    styleCardPanel(formCard, currentThemeMode());
    auto *formLayout = new QFormLayout(formCard);
    formLayout->setContentsMargins(14, 12, 14, 12);
    formLayout->setSpacing(8);

    mqBrokerSelect_ = new Select(formCard);
    mqBrokerSelect_->setObjectName(QStringLiteral("mqBrokerSelect"));
    mqBrokerSelect_->addItem(QStringLiteral("Kafka"), static_cast<int>(MqBrokerKind::Kafka));
    mqBrokerSelect_->addItem(QStringLiteral("RocketMQ"), static_cast<int>(MqBrokerKind::RocketMq));
    mqBrokerSelect_->addItem(QStringLiteral("RabbitMQ"), static_cast<int>(MqBrokerKind::RabbitMq));
    mqBrokerSelect_->addItem(QStringLiteral("Pulsar"), static_cast<int>(MqBrokerKind::Pulsar));

    mqTopicEdit_ = new TextInput(formCard);
    mqTopicEdit_->setObjectName(QStringLiteral("mqTopicEdit"));
    mqTopicEdit_->setPlaceholderText(QStringLiteral("Topic 或 Queue 名称（例如 orders.dlq）"));

    mqGroupEdit_ = new TextInput(formCard);
    mqGroupEdit_->setObjectName(QStringLiteral("mqGroupEdit"));
    mqGroupEdit_->setPlaceholderText(QStringLiteral("Consumer Group / Subscription / RabbitMQ VHost"));

    mqTargetEdit_ = new TextInput(formCard);
    mqTargetEdit_->setObjectName(QStringLiteral("mqTargetEdit"));
    mqTargetEdit_->setPlaceholderText(QStringLiteral("earliest / latest / 数字位点 / ISO 时间（如 2026-01-01T00:00:00Z）"));

    formLayout->addRow(QStringLiteral("消息中间件"), mqBrokerSelect_);
    formLayout->addRow(QStringLiteral("Topic / Queue"), mqTopicEdit_);
    formLayout->addRow(QStringLiteral("消费组 / VHost"), mqGroupEdit_);
    formLayout->addRow(QStringLiteral("目标位点 / 时间"), mqTargetEdit_);
    layout->addWidget(formCard);

    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(8);
    mqGenerateButton_ = new Button(QStringLiteral("生成安全命令"), QStringLiteral("mqGenerateBtn"), QuickActionIcon::Repair, page);
    mqCopyButton_ = new Button(QStringLiteral("复制命令"), QStringLiteral("mqCopyBtn"), QuickActionIcon::Copy, page);
    mqSafetyBadge_ = makeBadgeLabel(QStringLiteral("未生成"), QStringLiteral("info"), page);
    mqSafetyBadge_->setObjectName(QStringLiteral("mqSafetyBadge"));
    actionRow->addWidget(mqGenerateButton_);
    actionRow->addWidget(mqCopyButton_);
    actionRow->addStretch();
    actionRow->addWidget(mqSafetyBadge_);
    layout->addLayout(actionRow);

    mqWarningCard_ = new QFrame(page);
    mqWarningCard_->setObjectName(QStringLiteral("mqWarningCard"));
    styleCardPanel(mqWarningCard_, currentThemeMode());
    auto *warnLayout = new QVBoxLayout(mqWarningCard_);
    warnLayout->setContentsMargins(12, 10, 12, 10);
    mqWarningLabel_ = new QLabel(
        QStringLiteral("填写参数后将执行安全字符校验并生成只读命令预览，不会自动对集群执行变更。"),
        mqWarningCard_);
    mqWarningLabel_->setObjectName(QStringLiteral("mqWarningLabel"));
    mqWarningLabel_->setWordWrap(true);
    warnLayout->addWidget(mqWarningLabel_);
    layout->addWidget(mqWarningCard_);

    mqCommandPreview_ = new QPlainTextEdit(page);
    mqCommandPreview_->setObjectName(QStringLiteral("mqCommandPreview"));
    mqCommandPreview_->setReadOnly(true);
    mqCommandPreview_->setPlaceholderText(QStringLiteral("生成的 CLI 排障 / 位点重置命令将显示在此处"));
    layout->addWidget(mqCommandPreview_, 1);

    connect(mqGenerateButton_, &QToolButton::clicked, this, &MqSshToolsDialog::generateMqCommand);
    connect(mqCopyButton_, &QToolButton::clicked, this, &MqSshToolsDialog::copyMqCommand);
    connect(mqBrokerSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (!mqTopicEdit_->text().trimmed().isEmpty() && !mqTargetEdit_->text().trimmed().isEmpty())
                    generateMqCommand();
            });

    return page;
}

QWidget *MqSshToolsDialog::buildSshTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(10);

    allPresets_ = builtinSshCommandPalette();

    // Top: searchable command palette
    auto *filterRow = new QHBoxLayout;
    filterRow->setSpacing(8);
    sshSearchEdit_ = new TextInput(page);
    sshSearchEdit_->setObjectName(QStringLiteral("sshSearchEdit"));
    sshSearchEdit_->setPlaceholderText(QStringLiteral("搜索 SSH 运维命令（名称、命令或说明）"));

    sshCategorySelect_ = new Select(page);
    sshCategorySelect_->setObjectName(QStringLiteral("sshCategorySelect"));
    sshCategorySelect_->addItem(QStringLiteral("全部分类"), QString());
    QSet<QString> seenCategories;
    for (const SshCommandPreset &preset : allPresets_) {
        if (!seenCategories.contains(preset.category)) {
            seenCategories.insert(preset.category);
            sshCategorySelect_->addItem(preset.category, preset.category);
        }
    }

    sshCopyPresetButton_ = new Button(QStringLiteral("复制选中命令"), QStringLiteral("sshCopyPresetBtn"), QuickActionIcon::Copy, page);

    filterRow->addWidget(sshSearchEdit_, 1);
    filterRow->addWidget(sshCategorySelect_);
    filterRow->addWidget(sshCopyPresetButton_);
    layout->addLayout(filterRow);

    sshPresetsModel_ = new QStandardItemModel(0, 4, page);
    sshPresetsModel_->setHorizontalHeaderLabels({
        QStringLiteral("分类"),
        QStringLiteral("命令名称"),
        QStringLiteral("命令内容"),
        QStringLiteral("说明"),
    });

    sshPresetsTable_ = new QTableView(page);
    sshPresetsTable_->setObjectName(QStringLiteral("sshPresetsTable"));
    sshPresetsTable_->setModel(sshPresetsModel_);
    sshPresetsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    sshPresetsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    sshPresetsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    sshPresetsTable_->setAlternatingRowColors(true);
    sshPresetsTable_->verticalHeader()->hide();
    sshPresetsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    sshPresetsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    sshPresetsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    sshPresetsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    layout->addWidget(sshPresetsTable_, 1);

    sshSelectedCommandEdit_ = new QPlainTextEdit(page);
    sshSelectedCommandEdit_->setObjectName(QStringLiteral("sshSelectedCommandEdit"));
    sshSelectedCommandEdit_->setReadOnly(true);
    sshSelectedCommandEdit_->setMaximumHeight(64);
    sshSelectedCommandEdit_->setPlaceholderText(QStringLiteral("选中命令的完整内容"));
    layout->addWidget(sshSelectedCommandEdit_);

    // Bottom: server-to-server scp -3 planner
    auto *scpCard = new QFrame(page);
    scpCard->setObjectName(QStringLiteral("scpPlannerCard"));
    styleCardPanel(scpCard, currentThemeMode());
    auto *scpLayout = new QVBoxLayout(scpCard);
    scpLayout->setContentsMargins(12, 10, 12, 10);
    scpLayout->setSpacing(8);

    auto *scpHeader = new QHBoxLayout;
    auto *scpTitle = new QLabel(QStringLiteral("服务器直传计划（scp -3）"), scpCard);
    scpTitle->setObjectName(QStringLiteral("sectionTitle"));
    scpStatusBadge_ = makeBadgeLabel(QStringLiteral("待生成"), QStringLiteral("info"), scpCard);
    scpStatusBadge_->setObjectName(QStringLiteral("scpStatusBadge"));
    scpHeader->addWidget(scpTitle);
    scpHeader->addStretch();
    scpHeader->addWidget(scpStatusBadge_);
    scpLayout->addLayout(scpHeader);

    auto *grid = new QHBoxLayout;
    grid->setSpacing(8);

    scpSrcHostEdit_ = new TextInput(scpCard);
    scpSrcHostEdit_->setObjectName(QStringLiteral("scpSrcHostEdit"));
    scpSrcHostEdit_->setPlaceholderText(QStringLiteral("源主机（如 ops@10.0.1.10）"));

    scpSrcPathEdit_ = new TextInput(scpCard);
    scpSrcPathEdit_->setObjectName(QStringLiteral("scpSrcPathEdit"));
    scpSrcPathEdit_->setPlaceholderText(QStringLiteral("源路径（如 /var/backups/db.sql.zst）"));

    scpDstHostEdit_ = new TextInput(scpCard);
    scpDstHostEdit_->setObjectName(QStringLiteral("scpDstHostEdit"));
    scpDstHostEdit_->setPlaceholderText(QStringLiteral("目标主机（如 ops@10.0.1.20）"));

    scpDstPathEdit_ = new TextInput(scpCard);
    scpDstPathEdit_->setObjectName(QStringLiteral("scpDstPathEdit"));
    scpDstPathEdit_->setPlaceholderText(QStringLiteral("目标路径（如 /data/restore/）"));

    scpPortSpin_ = new NumberInput(scpCard);
    scpPortSpin_->setObjectName(QStringLiteral("scpPortSpin"));
    scpPortSpin_->setRange(1, 65535);
    scpPortSpin_->setValue(22);

    grid->addWidget(scpSrcHostEdit_, 2);
    grid->addWidget(scpSrcPathEdit_, 3);
    grid->addWidget(scpDstHostEdit_, 2);
    grid->addWidget(scpDstPathEdit_, 3);
    grid->addWidget(scpPortSpin_, 1);
    scpLayout->addLayout(grid);

    auto *scpActions = new QHBoxLayout;
    scpGenerateButton_ = new Button(QStringLiteral("生成直传计划"), QStringLiteral("scpGenerateBtn"), QuickActionIcon::Export, scpCard);
    scpCopyButton_ = new Button(QStringLiteral("复制参数命令"), QStringLiteral("scpCopyBtn"), QuickActionIcon::Copy, scpCard);
    scpActions->addWidget(scpGenerateButton_);
    scpActions->addWidget(scpCopyButton_);
    scpActions->addStretch();
    scpLayout->addLayout(scpActions);

    scpPlanPreview_ = new QPlainTextEdit(scpCard);
    scpPlanPreview_->setObjectName(QStringLiteral("scpPlanPreview"));
    scpPlanPreview_->setReadOnly(true);
    scpPlanPreview_->setMaximumHeight(68);
    scpPlanPreview_->setPlaceholderText(QStringLiteral("安全校验后的 scp -3 参数列表预览"));
    scpLayout->addWidget(scpPlanPreview_);

    layout->addWidget(scpCard);

    connect(sshSearchEdit_, &QLineEdit::textChanged, this, &MqSshToolsDialog::refreshSshPaletteTable);
    connect(sshCategorySelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { refreshSshPaletteTable(); });
    connect(sshPresetsTable_->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, &MqSshToolsDialog::onSshPresetSelectionChanged);
    connect(sshCopyPresetButton_, &QToolButton::clicked, this, &MqSshToolsDialog::copySelectedSshCommand);
    connect(scpGenerateButton_, &QToolButton::clicked, this, &MqSshToolsDialog::generateTransferPlan);
    connect(scpCopyButton_, &QToolButton::clicked, this, &MqSshToolsDialog::copyTransferPlan);

    refreshSshPaletteTable();
    return page;
}

void MqSshToolsDialog::decodeProtobufInput() {
    pbTree_->clear();
    pbFormattedEdit_->clear();
    lastFormattedTree_.clear();

    QString detectedFormat;
    QString parseError;
    const QByteArray rawBytes = decodeInputPayload(
        pbInputEdit_->toPlainText(), pbEncodingSelect_->currentData().toInt(), detectedFormat, parseError);
    if (!parseError.isEmpty()) {
        updateBadgeAppearance(pbStatusBadge_, parseError, QStringLiteral("danger"));
        return;
    }

    QString wireError;
    const QVector<ProtobufFieldNode> nodes = decodeProtobufWire(rawBytes, 4, &wireError);
    if (!wireError.isEmpty()) {
        updateBadgeAppearance(pbStatusBadge_, quesail::trText(QStringLiteral("解码失败：%1")).arg(wireError), QStringLiteral("danger"));
        return;
    }

    populateTreeItems(nodes, nullptr);
    pbTree_->expandAll();
    lastFormattedTree_ = formatProtobufTree(nodes);
    pbFormattedEdit_->setPlainText(lastFormattedTree_);
    updateBadgeAppearance(
        pbStatusBadge_,
        quesail::trText(QStringLiteral("%1 · %2 字节 · %3 个顶层字段"))
            .arg(detectedFormat)
            .arg(rawBytes.size())
            .arg(nodes.size()),
        QStringLiteral("success"));
}

void MqSshToolsDialog::loadProtobufSample() {
    // Field 1: varint 42 (08 2a)
    // Field 2: string "quesail" (12 07 71 75 65 73 61 69 6c)
    // Field 3: nested message { field 1 = varint 7 (08 07), field 2 = "ok" (12 02 6f 6b) } -> (1a 06 08 07 12 02 6f 6b)
    pbEncodingSelect_->setCurrentIndex(1); // Hex
    pbInputEdit_->setPlainText(
        QStringLiteral("08 2a 12 07 71 75 65 73 61 69 6c 1a 06 08 07 12 02 6f 6b"));
    decodeProtobufInput();
}

void MqSshToolsDialog::clearProtobufInput() {
    pbInputEdit_->clear();
    pbTree_->clear();
    pbFormattedEdit_->clear();
    lastFormattedTree_.clear();
    updateBadgeAppearance(pbStatusBadge_, QStringLiteral("待解码"), QStringLiteral("info"));
}

void MqSshToolsDialog::copyProtobufTreeText() {
    if (!lastFormattedTree_.isEmpty())
        QApplication::clipboard()->setText(lastFormattedTree_);
}

void MqSshToolsDialog::populateTreeItems(const QVector<ProtobufFieldNode> &nodes,
                                         QTreeWidgetItem *parentItem) {
    for (const ProtobufFieldNode &node : nodes) {
        auto *item = parentItem
            ? new QTreeWidgetItem(parentItem)
            : new QTreeWidgetItem(pbTree_);
        item->setText(0, QStringLiteral("#%1").arg(node.fieldNumber));
        item->setText(1, node.wireTypeName);
        item->setText(2, node.decodedPreview);
        if (!node.children.isEmpty())
            populateTreeItems(node.children, item);
    }
}

void MqSshToolsDialog::generateMqCommand() {
    const auto broker = static_cast<MqBrokerKind>(mqBrokerSelect_->currentData().toInt());
    QString warning;
    const QString cmd = buildMqSafeResetCommand(
        broker,
        mqTopicEdit_->text(),
        mqGroupEdit_->text(),
        mqTargetEdit_->text(),
        &warning);

    mqWarningLabel_->setText(warning);
    mqCommandPreview_->setPlainText(cmd);

    if (cmd.isEmpty()) {
        updateBadgeAppearance(mqSafetyBadge_, QStringLiteral("校验未通过"), QStringLiteral("danger"));
    } else {
        updateBadgeAppearance(mqSafetyBadge_, QStringLiteral("已生成安全预览（需人工确认）"), QStringLiteral("warning"));
    }
}

void MqSshToolsDialog::copyMqCommand() {
    const QString text = mqCommandPreview_->toPlainText();
    if (!text.isEmpty())
        QApplication::clipboard()->setText(text);
}

void MqSshToolsDialog::refreshSshPaletteTable() {
    const QString query = sshSearchEdit_->text().trimmed().toLower();
    const QString selectedCategory = sshCategorySelect_->currentData().toString();

    filteredPresets_.clear();
    sshPresetsModel_->removeRows(0, sshPresetsModel_->rowCount());

    for (const SshCommandPreset &preset : allPresets_) {
        if (!selectedCategory.isEmpty() && preset.category != selectedCategory)
            continue;
        if (!query.isEmpty()) {
            const bool matches =
                preset.name.toLower().contains(query) ||
                preset.command.toLower().contains(query) ||
                preset.description.toLower().contains(query) ||
                preset.category.toLower().contains(query);
            if (!matches)
                continue;
        }
        filteredPresets_.append(preset);
        QList<QStandardItem *> row;
        row << new QStandardItem(preset.category)
            << new QStandardItem(preset.name)
            << new QStandardItem(preset.command)
            << new QStandardItem(preset.description);
        sshPresetsModel_->appendRow(row);
    }

    if (!filteredPresets_.isEmpty())
        sshPresetsTable_->selectRow(0);
    else
        sshSelectedCommandEdit_->clear();
}

void MqSshToolsDialog::onSshPresetSelectionChanged() {
    const auto rows = sshPresetsTable_->selectionModel()->selectedRows();
    if (rows.isEmpty()) {
        sshSelectedCommandEdit_->clear();
        return;
    }
    const int rowIdx = rows.first().row();
    if (rowIdx >= 0 && rowIdx < filteredPresets_.size())
        sshSelectedCommandEdit_->setPlainText(filteredPresets_.at(rowIdx).command);
}

void MqSshToolsDialog::copySelectedSshCommand() {
    const QString text = sshSelectedCommandEdit_->toPlainText();
    if (!text.isEmpty())
        QApplication::clipboard()->setText(text);
}

void MqSshToolsDialog::generateTransferPlan() {
    const QStringList args = buildServerTransferPlan(
        scpSrcHostEdit_->text(),
        scpSrcPathEdit_->text(),
        scpDstHostEdit_->text(),
        scpDstPathEdit_->text(),
        scpPortSpin_->value());

    if (args.isEmpty()) {
        scpPlanPreview_->clear();
        updateBadgeAppearance(scpStatusBadge_, QStringLiteral("参数无效或含非法字符"), QStringLiteral("danger"));
        return;
    }

    scpPlanPreview_->setPlainText(args.join(QLatin1Char(' ')));
    updateBadgeAppearance(scpStatusBadge_, QStringLiteral("参数校验通过"), QStringLiteral("success"));
}

void MqSshToolsDialog::copyTransferPlan() {
    const QString text = scpPlanPreview_->toPlainText();
    if (!text.isEmpty())
        QApplication::clipboard()->setText(text);
}
