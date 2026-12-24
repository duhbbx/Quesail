// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "nacos_tools_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QMetaObject>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

QLabel *makeSectionTitle(const QString &text, QWidget *parent, int deltaPx = 1) {
    auto *label = new QLabel(text, parent);
    applyRelativeFont(label, deltaPx, true);
    return label;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);
    if (!title.isEmpty())
        layout->addWidget(makeSectionTitle(title, card));
    return layout;
}

PushButton *makeBtn(const QString &text, QWidget *parent, const QString &objName = {}, bool primary = false) {
    auto *btn = new PushButton(text, parent);
    if (!objName.isEmpty())
        btn->setObjectName(objName);
    if (primary)
        btn->setProperty("primary", true);
    return btn;
}

TextInput *makeField(const QString &placeholder, QWidget *parent, const QString &text = {}, const QString &objName = {}) {
    auto *edit = new TextInput(parent);
    if (!objName.isEmpty())
        edit->setObjectName(objName);
    if (!placeholder.isEmpty())
        edit->setPlaceholderText(placeholder);
    if (!text.isEmpty())
        edit->setText(text);
    return edit;
}

NumberInput *makeSpin(int minVal, int maxVal, int val, QWidget *parent, const QString &objName = {}) {
    auto *spin = new NumberInput(parent);
    if (!objName.isEmpty())
        spin->setObjectName(objName);
    spin->setRange(minVal, maxVal);
    spin->setValue(val);
    return spin;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        auto *item = new QTableWidgetItem(values.at(c));
        item->setTextAlignment(c < int(aligns.size()) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter));
        table->setItem(row, c, item);
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const int port = profile.port > 0 ? profile.port : 8848;
    const QString ns = profile.database.trimmed().isEmpty() ? QStringLiteral("public") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? trText(QStringLiteral("匿名")) : profile.user.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4  ·  %5").arg(name, host).arg(port).arg(ns, user);
}

QString diffKindLabel(NacosDiffKind kind) {
    switch (kind) {
    case NacosDiffKind::Added:
        return trText(QStringLiteral("新增"));
    case NacosDiffKind::Removed:
        return trText(QStringLiteral("仅目标存在"));
    case NacosDiffKind::Modified:
        return trText(QStringLiteral("已修改"));
    case NacosDiffKind::Unchanged:
        break;
    }
    return trText(QStringLiteral("一致"));
}

QString yn(bool v) {
    return v ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
}

} // namespace

NacosToolsDialog::NacosToolsDialog(const ConnectionProfile &profile,
                                   QWidget *parent,
                                   int initialTab,
                                   const QString &initialNamespace,
                                   const QString &initialDataId)
    : Dialog(parent),
      profile_(profile),
      initialNamespace_(initialNamespace.trimmed().isEmpty()
                            ? (profile.database.trimmed().isEmpty() ? QStringLiteral("public") : profile.database.trimmed())
                            : initialNamespace.trimmed()),
      initialDataId_(initialDataId.trimmed()) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("nacosDbaDialog"));
    setWindowTitle(trText(QStringLiteral("Nacos 运维工具箱")));
    resize(1040, 720);
    setMinimumSize(880, 580);
    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    if (initialTab >= 0 && pages_ && initialTab < pages_->count())
        switchToPage(initialTab);
    setStatusMessage(trText(QStringLiteral("就绪")));
}

NacosToolsDialog::~NacosToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void NacosToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);
    root->addWidget(buildHeaderCard());

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    auto *topPane = new QWidget(splitter);
    auto *topLayout = new QHBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(10);

    sidebar_ = new CategoryList(topPane);
    sidebar_->setObjectName(QStringLiteral("nacosDbaSidebar"));
    sidebar_->setFixedWidth(196);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("跨环境 Diff 与同步")),
        trText(QStringLiteral("格式校验与历史回滚")),
        trText(QStringLiteral("服务注册与健康检查")),
        trText(QStringLiteral("集群与权限运维"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("nacosDbaPages"));
    pages_->addWidget(buildDiffSyncPage());
    pages_->addWidget(buildFormatHistoryPage());
    pages_->addWidget(buildServiceHealthPage());
    pages_->addWidget(buildClusterRbacPage());
    topLayout->addWidget(pages_, 1);
    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    sidebar_->setCurrentRow(0);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{510, 150});
    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *NacosToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *NacosToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *NacosToolsDialog::makeStyledTable(const QStringList &headers,
                                                const QVector<int> &widths,
                                                const QString &objectName,
                                                QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setObjectName(objectName);
    table->setHorizontalHeaderLabels(headers);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(28);
    table->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i) {
        if (widths.at(i) > 0)
            table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *NacosToolsDialog::buildHeaderCard() {
    auto *card = makeCard(this);
    auto *layout = new QHBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);

    auto *iconLabel = new QLabel(card);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setPixmap(databaseIcon(profile_.driver).pixmap(28, 28));
    layout->addWidget(iconLabel);

    auto *textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(2);
    auto *title = new QLabel(trText(QStringLiteral("Nacos 运维工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(QStringLiteral("Nacos"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("nacosDbaEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("nacosDbaStatusBadge"));
    refreshStatusBtn_ = makeBtn(trText(QStringLiteral("检查状态")), card, QStringLiteral("nacosDbaRefreshBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshServerState(); });

    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *NacosToolsDialog::buildDiffSyncPage() {
    auto *page = new QWidget();
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    auto *card = makeCard(page);
    auto *layout = makeCardLayout(card, trText(QStringLiteral("跨命名空间 / 跨分组配置 Diff 与同步规划")));

    auto *grid = new QGridLayout();
    grid->setSpacing(8);
    diffSourceNsInput_ = makeField(QStringLiteral("dev"), card, initialNamespace_, QStringLiteral("nacosDbaDiffSrcNs"));
    diffTargetNsInput_ = makeField(QStringLiteral("prod"), card, QStringLiteral("prod"), QStringLiteral("nacosDbaDiffDstNs"));
    diffGroupInput_ = makeField(QStringLiteral("DEFAULT_GROUP"), card, QStringLiteral("DEFAULT_GROUP"), QStringLiteral("nacosDbaDiffGroup"));
    diffDataIdInput_ = makeField(QStringLiteral("application.yaml"), card,
                                 initialDataId_.isEmpty() ? QStringLiteral("application.yaml") : initialDataId_,
                                 QStringLiteral("nacosDbaDiffDataId"));
    diffTargetIdInput_ = makeField(trText(QStringLiteral("可选，更新时用于 expectedId")), card, QStringLiteral("1"), QStringLiteral("nacosDbaDiffTargetId"));
    diffTargetModifiedInput_ = makeField(trText(QStringLiteral("可选，更新时用于 expectedModified")), card, QStringLiteral("1700000000000"), QStringLiteral("nacosDbaDiffTargetMod"));

    diffTypeSelect_ = new Select(card);
    diffTypeSelect_->setObjectName(QStringLiteral("nacosDbaDiffType"));
    diffTypeSelect_->addItem(QStringLiteral("yaml"), QStringLiteral("yaml"));
    diffTypeSelect_->addItem(QStringLiteral("properties"), QStringLiteral("properties"));
    diffTypeSelect_->addItem(QStringLiteral("json"), QStringLiteral("json"));
    diffTypeSelect_->addItem(QStringLiteral("text"), QStringLiteral("text"));

    diffIncludeDeletesCheck_ = new CheckBox(trText(QStringLiteral("包含目标删除计划")), card);

    grid->addWidget(new QLabel(trText(QStringLiteral("源命名空间")), card), 0, 0);
    grid->addWidget(diffSourceNsInput_, 0, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("目标命名空间")), card), 0, 2);
    grid->addWidget(diffTargetNsInput_, 0, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("分组")), card), 1, 0);
    grid->addWidget(diffGroupInput_, 1, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("配置 ID")), card), 1, 2);
    grid->addWidget(diffDataIdInput_, 1, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("目标记录 ID")), card), 2, 0);
    grid->addWidget(diffTargetIdInput_, 2, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("目标修改时间")), card), 2, 2);
    grid->addWidget(diffTargetModifiedInput_, 2, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("配置类型")), card), 3, 0);
    grid->addWidget(diffTypeSelect_, 3, 1);
    grid->addWidget(diffIncludeDeletesCheck_, 3, 2, 1, 2);
    layout->addLayout(grid);

    auto *editors = new QHBoxLayout();
    auto *srcCol = new QVBoxLayout();
    srcCol->addWidget(new QLabel(trText(QStringLiteral("源配置内容（例如 DEV）")), card));
    diffSourceContent_ = new MultiLineInput(card);
    diffSourceContent_->setObjectName(QStringLiteral("nacosDbaDiffSrcContent"));
    diffSourceContent_->setProperty("i18nSkip", true);
    diffSourceContent_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    diffSourceContent_->setMinimumHeight(110);
    srcCol->addWidget(diffSourceContent_);

    auto *dstCol = new QVBoxLayout();
    dstCol->addWidget(new QLabel(trText(QStringLiteral("目标配置内容（例如 PROD，留空视为新增）")), card));
    diffTargetContent_ = new MultiLineInput(card);
    diffTargetContent_->setObjectName(QStringLiteral("nacosDbaDiffDstContent"));
    diffTargetContent_->setProperty("i18nSkip", true);
    diffTargetContent_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    diffTargetContent_->setMinimumHeight(110);
    dstCol->addWidget(diffTargetContent_);
    editors->addLayout(srcCol, 1);
    editors->addLayout(dstCol, 1);
    layout->addLayout(editors);

    auto *btnRow = new QHBoxLayout();
    diffLoadLiveBtn_ = makeBtn(trText(QStringLiteral("读取线上列表")), card, QStringLiteral("nacosDbaDiffLoadLiveBtn"));
    auto *compareBtn = makeBtn(trText(QStringLiteral("对比差异")), card, QStringLiteral("nacosDbaDiffCompareBtn"), true);
    auto *cmdBtn = makeBtn(trText(QStringLiteral("预览同步指令")), card, QStringLiteral("nacosDbaPreviewSyncCmdBtn"));
    auto *scriptBtn = makeBtn(trText(QStringLiteral("预览同步脚本")), card, QStringLiteral("nacosDbaPreviewSyncScriptBtn"));
    connect(diffLoadLiveBtn_, &PushButton::clicked, this, [this] { onLoadLiveDiffConfigs(); });
    connect(compareBtn, &PushButton::clicked, this, [this] { onCompareConfigs(); });
    connect(cmdBtn, &PushButton::clicked, this, [this] { previewSyncCommands(); });
    connect(scriptBtn, &PushButton::clicked, this, [this] { previewSyncScript(); });
    btnRow->addWidget(diffLoadLiveBtn_);
    btnRow->addStretch(1);
    btnRow->addWidget(compareBtn);
    btnRow->addWidget(cmdBtn);
    btnRow->addWidget(scriptBtn);
    layout->addLayout(btnRow);

    diffSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未执行对比")), card);
    diffSummaryLabel_->setProperty("muted", true);
    layout->addWidget(diffSummaryLabel_);

    diffTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("状态")),
            trText(QStringLiteral("分组")),
            trText(QStringLiteral("配置 ID")),
            trText(QStringLiteral("源 MD5")),
            trText(QStringLiteral("目标 MD5")),
            trText(QStringLiteral("变更行数"))
        },
        QVector<int>{88, 120, 170, 110, 110, 90},
        QStringLiteral("nacosDbaDiffTable"), card);
    diffTable_->setMinimumHeight(110);
    layout->addWidget(diffTable_);

    pageLayout->addWidget(card);
    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *NacosToolsDialog::buildFormatHistoryPage() {
    auto *page = new QWidget();
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    auto *fmtCard = makeCard(page);
    auto *fmtLayout = makeCardLayout(fmtCard, trText(QStringLiteral("格式校验与互转（properties / json / yaml）")));

    auto *grid = new QGridLayout();
    grid->setSpacing(8);
    fmtNsInput_ = makeField(QStringLiteral("public"), fmtCard, initialNamespace_, QStringLiteral("nacosDbaFmtNs"));
    fmtGroupInput_ = makeField(QStringLiteral("DEFAULT_GROUP"), fmtCard, QStringLiteral("DEFAULT_GROUP"), QStringLiteral("nacosDbaFmtGroup"));
    fmtDataIdInput_ = makeField(QStringLiteral("app.yaml"), fmtCard,
                                initialDataId_.isEmpty() ? QStringLiteral("app.yaml") : initialDataId_,
                                QStringLiteral("nacosDbaFmtDataId"));
    fmtHistoryIdInput_ = makeField(trText(QStringLiteral("可选历史版本 ID（nid）")), fmtCard, {}, QStringLiteral("nacosDbaFmtHistoryId"));

    fmtSourceSelect_ = new Select(fmtCard);
    fmtSourceSelect_->setObjectName(QStringLiteral("nacosDbaFmtSrc"));
    fmtSourceSelect_->addItem(trText(QStringLiteral("自动识别")), QStringLiteral("auto"));
    fmtSourceSelect_->addItem(QStringLiteral("properties"), QStringLiteral("properties"));
    fmtSourceSelect_->addItem(QStringLiteral("json"), QStringLiteral("json"));
    fmtSourceSelect_->addItem(QStringLiteral("yaml"), QStringLiteral("yaml"));

    fmtTargetSelect_ = new Select(fmtCard);
    fmtTargetSelect_->setObjectName(QStringLiteral("nacosDbaFmtDst"));
    fmtTargetSelect_->addItem(QStringLiteral("yaml"), QStringLiteral("yaml"));
    fmtTargetSelect_->addItem(QStringLiteral("json"), QStringLiteral("json"));
    fmtTargetSelect_->addItem(QStringLiteral("properties"), QStringLiteral("properties"));

    grid->addWidget(new QLabel(trText(QStringLiteral("命名空间")), fmtCard), 0, 0);
    grid->addWidget(fmtNsInput_, 0, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("分组")), fmtCard), 0, 2);
    grid->addWidget(fmtGroupInput_, 0, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("配置 ID")), fmtCard), 1, 0);
    grid->addWidget(fmtDataIdInput_, 1, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("历史版本 ID")), fmtCard), 1, 2);
    grid->addWidget(fmtHistoryIdInput_, 1, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("源格式")), fmtCard), 2, 0);
    grid->addWidget(fmtSourceSelect_, 2, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("目标格式")), fmtCard), 2, 2);
    grid->addWidget(fmtTargetSelect_, 2, 3);
    fmtLayout->addLayout(grid);

    fmtContentInput_ = new MultiLineInput(fmtCard);
    fmtContentInput_->setObjectName(QStringLiteral("nacosDbaFmtContent"));
    fmtContentInput_->setProperty("i18nSkip", true);
    fmtContentInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    fmtContentInput_->setMinimumHeight(110);
    fmtContentInput_->setPlaceholderText(trText(QStringLiteral("在此粘贴 properties / json / yaml 配置内容")));
    fmtLayout->addWidget(fmtContentInput_);

    fmtResultLabel_ = new QLabel(trText(QStringLiteral("尚未执行校验")), fmtCard);
    fmtResultLabel_->setProperty("muted", true);
    fmtLayout->addWidget(fmtResultLabel_);

    auto *fmtBtns = new QHBoxLayout();
    auto *validateBtn = makeBtn(trText(QStringLiteral("校验格式")), fmtCard, QStringLiteral("nacosDbaValidateBtn"), true);
    auto *convertBtn = makeBtn(trText(QStringLiteral("转换格式")), fmtCard, QStringLiteral("nacosDbaConvertBtn"));
    historyLoadLiveBtn_ = makeBtn(trText(QStringLiteral("查询线上历史")), fmtCard, QStringLiteral("nacosDbaHistoryLoadLiveBtn"));
    auto *histCmdBtn = makeBtn(trText(QStringLiteral("预览历史指令")), fmtCard, QStringLiteral("nacosDbaPreviewHistCmdBtn"));
    auto *histScriptBtn = makeBtn(trText(QStringLiteral("预览历史脚本")), fmtCard, QStringLiteral("nacosDbaPreviewHistScriptBtn"));
    auto *rollbackBtn = makeBtn(trText(QStringLiteral("预览回滚脚本")), fmtCard, QStringLiteral("nacosDbaPreviewRollbackBtn"));
    connect(validateBtn, &PushButton::clicked, this, [this] { onValidateConfig(); });
    connect(convertBtn, &PushButton::clicked, this, [this] { onConvertConfig(); });
    connect(historyLoadLiveBtn_, &PushButton::clicked, this, [this] { onLoadLiveHistory(); });
    connect(histCmdBtn, &PushButton::clicked, this, [this] { previewHistoryCommand(); });
    connect(histScriptBtn, &PushButton::clicked, this, [this] { previewHistoryScript(); });
    connect(rollbackBtn, &PushButton::clicked, this, [this] { previewRollbackScript(); });
    fmtBtns->addWidget(validateBtn);
    fmtBtns->addWidget(convertBtn);
    fmtBtns->addStretch(1);
    fmtBtns->addWidget(historyLoadLiveBtn_);
    fmtBtns->addWidget(histCmdBtn);
    fmtBtns->addWidget(histScriptBtn);
    fmtBtns->addWidget(rollbackBtn);
    fmtLayout->addLayout(fmtBtns);
    pageLayout->addWidget(fmtCard);

    auto *listenCard = makeCard(page);
    auto *listenLayout = makeCardLayout(listenCard, trText(QStringLiteral("监听客户端 MD5 一致性检查")));
    listenerInput_ = new MultiLineInput(listenCard);
    listenerInput_->setObjectName(QStringLiteral("nacosDbaListenerInput"));
    listenerInput_->setProperty("i18nSkip", true);
    listenerInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    listenerInput_->setMinimumHeight(76);
    listenerInput_->setPlaceholderText(trText(QStringLiteral("粘贴 listener 接口 JSON 或每行 `client_ip=md5`")));
    listenLayout->addWidget(listenerInput_);

    auto *listenBtns = new QHBoxLayout();
    listenerSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未执行一致性核对")), listenCard);
    listenerSummaryLabel_->setProperty("muted", true);
    auto *checkListenBtn = makeBtn(trText(QStringLiteral("核对 MD5")), listenCard, QStringLiteral("nacosDbaCheckListenerBtn"), true);
    auto *listenScriptBtn = makeBtn(trText(QStringLiteral("预览监听脚本")), listenCard, QStringLiteral("nacosDbaPreviewListenerScriptBtn"));
    connect(checkListenBtn, &PushButton::clicked, this, [this] { onCheckListeners(); });
    connect(listenScriptBtn, &PushButton::clicked, this, [this] { previewListenerScript(); });
    listenBtns->addWidget(listenerSummaryLabel_, 1);
    listenBtns->addWidget(checkListenBtn);
    listenBtns->addWidget(listenScriptBtn);
    listenLayout->addLayout(listenBtns);

    listenerTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("客户端 IP")),
            trText(QStringLiteral("上报 MD5")),
            trText(QStringLiteral("状态"))
        },
        QVector<int>{180, 280, 120},
        QStringLiteral("nacosDbaListenerTable"), listenCard);
    listenerTable_->setMinimumHeight(90);
    listenLayout->addWidget(listenerTable_);

    pageLayout->addWidget(listenCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *NacosToolsDialog::buildServiceHealthPage() {
    auto *page = new QWidget();
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    auto *svcCard = makeCard(page);
    auto *svcLayout = makeCardLayout(svcCard, trText(QStringLiteral("服务注册表与实例健康巡检")));

    auto *grid = new QGridLayout();
    grid->setSpacing(8);
    svcNsInput_ = makeField(QStringLiteral("public"), svcCard, initialNamespace_, QStringLiteral("nacosDbaSvcNs"));
    svcGroupInput_ = makeField(QStringLiteral("DEFAULT_GROUP"), svcCard, QStringLiteral("DEFAULT_GROUP"), QStringLiteral("nacosDbaSvcGroup"));
    svcNameInput_ = makeField(QStringLiteral("order-service"), svcCard, QStringLiteral("order-service"), QStringLiteral("nacosDbaSvcName"));
    svcHealthyOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅拉取健康实例")), svcCard);
    grid->addWidget(new QLabel(trText(QStringLiteral("命名空间")), svcCard), 0, 0);
    grid->addWidget(svcNsInput_, 0, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("分组")), svcCard), 0, 2);
    grid->addWidget(svcGroupInput_, 0, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("服务名")), svcCard), 1, 0);
    grid->addWidget(svcNameInput_, 1, 1);
    grid->addWidget(svcHealthyOnlyCheck_, 1, 2, 1, 2);
    svcLayout->addLayout(grid);

    svcInstancesJsonInput_ = new MultiLineInput(svcCard);
    svcInstancesJsonInput_->setObjectName(QStringLiteral("nacosDbaSvcJsonInput"));
    svcInstancesJsonInput_->setProperty("i18nSkip", true);
    svcInstancesJsonInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    svcInstancesJsonInput_->setMinimumHeight(88);
    svcInstancesJsonInput_->setPlaceholderText(trText(QStringLiteral("粘贴 /nacos/v2/ns/instance/list 返回的 JSON 以分析健康度")));
    svcLayout->addWidget(svcInstancesJsonInput_);

    auto *svcBtns = new QHBoxLayout();
    svcLoadLiveBtn_ = makeBtn(trText(QStringLiteral("读取线上服务")), svcCard, QStringLiteral("nacosDbaSvcLoadLiveBtn"));
    auto *analyzeBtn = makeBtn(trText(QStringLiteral("分析实例健康")), svcCard, QStringLiteral("nacosDbaAnalyzeSvcBtn"), true);
    auto *listScriptBtn = makeBtn(trText(QStringLiteral("预览查询脚本")), svcCard, QStringLiteral("nacosDbaPreviewInstListBtn"));
    connect(svcLoadLiveBtn_, &PushButton::clicked, this, [this] { onLoadLiveServices(); });
    connect(analyzeBtn, &PushButton::clicked, this, [this] { onInspectServiceHealth(); });
    connect(listScriptBtn, &PushButton::clicked, this, [this] { previewInstanceListScript(); });
    svcBtns->addWidget(svcLoadLiveBtn_);
    svcBtns->addStretch(1);
    svcBtns->addWidget(analyzeBtn);
    svcBtns->addWidget(listScriptBtn);
    svcLayout->addLayout(svcBtns);

    svcHealthSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未分析实例健康")), svcCard);
    svcHealthSummaryLabel_->setProperty("muted", true);
    svcLayout->addWidget(svcHealthSummaryLabel_);

    svcInstancesTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("集群")),
            QStringLiteral("IP"),
            trText(QStringLiteral("端口")),
            trText(QStringLiteral("权重")),
            trText(QStringLiteral("健康")),
            trText(QStringLiteral("启用")),
            trText(QStringLiteral("临时实例"))
        },
        QVector<int>{100, 140, 70, 70, 70, 70, 80},
        QStringLiteral("nacosDbaSvcTable"), svcCard);
    svcInstancesTable_->setMinimumHeight(100);
    svcLayout->addWidget(svcInstancesTable_);
    pageLayout->addWidget(svcCard);

    auto *updCard = makeCard(page);
    auto *updLayout = makeCardLayout(updCard, trText(QStringLiteral("实例上下线与权重调整脚本")));
    auto *uGrid = new QGridLayout();
    uGrid->setSpacing(8);
    instIpInput_ = makeField(QStringLiteral("10.0.0.12"), updCard, QStringLiteral("10.0.0.12"), QStringLiteral("nacosDbaInstIp"));
    instPortSpin_ = makeSpin(1, 65535, 8080, updCard, QStringLiteral("nacosDbaInstPort"));
    instClusterInput_ = makeField(QStringLiteral("DEFAULT"), updCard, QStringLiteral("DEFAULT"), QStringLiteral("nacosDbaInstCluster"));
    instWeightSpin_ = new DecimalInput(updCard);
    instWeightSpin_->setObjectName(QStringLiteral("nacosDbaInstWeight"));
    instWeightSpin_->setRange(0.0, 10000.0);
    instWeightSpin_->setDecimals(2);
    instWeightSpin_->setValue(1.0);
    instEnabledCheck_ = new CheckBox(trText(QStringLiteral("启用实例（上线）")), updCard);
    instEnabledCheck_->setChecked(true);
    instEphemeralCheck_ = new CheckBox(trText(QStringLiteral("临时实例（ephemeral）")), updCard);
    instEphemeralCheck_->setChecked(true);

    uGrid->addWidget(new QLabel(trText(QStringLiteral("实例 IP")), updCard), 0, 0);
    uGrid->addWidget(instIpInput_, 0, 1);
    uGrid->addWidget(new QLabel(trText(QStringLiteral("端口")), updCard), 0, 2);
    uGrid->addWidget(instPortSpin_, 0, 3);
    uGrid->addWidget(new QLabel(trText(QStringLiteral("集群名称")), updCard), 1, 0);
    uGrid->addWidget(instClusterInput_, 1, 1);
    uGrid->addWidget(new QLabel(trText(QStringLiteral("权重")), updCard), 1, 2);
    uGrid->addWidget(instWeightSpin_, 1, 3);
    uGrid->addWidget(instEnabledCheck_, 2, 0, 1, 2);
    uGrid->addWidget(instEphemeralCheck_, 2, 2, 1, 2);
    updLayout->addLayout(uGrid);

    auto *updRow = new QHBoxLayout();
    updRow->addStretch(1);
    auto *updScriptBtn = makeBtn(trText(QStringLiteral("预览变更脚本")), updCard, QStringLiteral("nacosDbaPreviewInstUpdateBtn"), true);
    connect(updScriptBtn, &PushButton::clicked, this, [this] { previewInstanceUpdateScript(); });
    updRow->addWidget(updScriptBtn);
    updLayout->addLayout(updRow);
    pageLayout->addWidget(updCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *NacosToolsDialog::buildClusterRbacPage() {
    auto *page = new QWidget();
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    auto *clusterCard = makeCard(page);
    auto *cLayout = makeCardLayout(clusterCard, trText(QStringLiteral("集群节点与 Raft 状态巡检")));
    clusterIncludeV2Check_ = new CheckBox(trText(QStringLiteral("同时包含 OpenAPI v2 节点与 Raft 元数据")), clusterCard);
    clusterIncludeV2Check_->setChecked(true);
    cLayout->addWidget(clusterIncludeV2Check_);

    clusterNodesJsonInput_ = new MultiLineInput(clusterCard);
    clusterNodesJsonInput_->setObjectName(QStringLiteral("nacosDbaClusterJson"));
    clusterNodesJsonInput_->setProperty("i18nSkip", true);
    clusterNodesJsonInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    clusterNodesJsonInput_->setMinimumHeight(80);
    clusterNodesJsonInput_->setPlaceholderText(trText(QStringLiteral("粘贴 /nacos/v2/core/cluster/node/list 返回的 JSON")));
    cLayout->addWidget(clusterNodesJsonInput_);

    auto *cBtns = new QHBoxLayout();
    clusterSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未解析集群节点")), clusterCard);
    clusterSummaryLabel_->setProperty("muted", true);
    auto *parseBtn = makeBtn(trText(QStringLiteral("解析节点状态")), clusterCard, QStringLiteral("nacosDbaParseClusterBtn"));
    auto *clusterScriptBtn = makeBtn(trText(QStringLiteral("预览巡检脚本")), clusterCard, QStringLiteral("nacosDbaPreviewClusterBtn"), true);
    connect(parseBtn, &PushButton::clicked, this, [this] { onParseClusterNodes(); });
    connect(clusterScriptBtn, &PushButton::clicked, this, [this] { previewClusterHealthScript(); });
    cBtns->addWidget(clusterSummaryLabel_, 1);
    cBtns->addWidget(parseBtn);
    cBtns->addWidget(clusterScriptBtn);
    cLayout->addLayout(cBtns);

    clusterNodesTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("节点地址")),
            trText(QStringLiteral("状态")),
            trText(QStringLiteral("Raft 角色")),
            trText(QStringLiteral("版本"))
        },
        QVector<int>{200, 90, 120, 120},
        QStringLiteral("nacosDbaClusterTable"), clusterCard);
    clusterNodesTable_->setMinimumHeight(90);
    cLayout->addWidget(clusterNodesTable_);
    pageLayout->addWidget(clusterCard);

    auto *rbacCard = makeCard(page);
    auto *rLayout = makeCardLayout(rbacCard, trText(QStringLiteral("命名空间与 RBAC 权限运维脚本（使用 NACOS_TOKEN 占位）")));
    auto *rGrid = new QGridLayout();
    rGrid->setSpacing(8);
    rbacNsIdInput_ = makeField(QStringLiteral("app-prod"), rbacCard, initialNamespace_, QStringLiteral("nacosDbaRbacNsId"));
    rbacNsNameInput_ = makeField(QStringLiteral("Production"), rbacCard, QStringLiteral("Production"), QStringLiteral("nacosDbaRbacNsName"));
    rbacNsDescInput_ = makeField(trText(QStringLiteral("命名空间说明")), rbacCard, {}, QStringLiteral("nacosDbaRbacNsDesc"));
    rbacUserInput_ = makeField(QStringLiteral("app_reader"), rbacCard, QStringLiteral("app_reader"), QStringLiteral("nacosDbaRbacUser"));
    rbacRoleInput_ = makeField(QStringLiteral("ROLE_CONFIG_READER"), rbacCard, QStringLiteral("ROLE_CONFIG_READER"), QStringLiteral("nacosDbaRbacRole"));
    rbacResourceInput_ = makeField(QStringLiteral("public:*:*"), rbacCard, QStringLiteral("public:*:*"), QStringLiteral("nacosDbaRbacRes"));
    rbacActionSelect_ = new Select(rbacCard);
    rbacActionSelect_->setObjectName(QStringLiteral("nacosDbaRbacAction"));
    rbacActionSelect_->addItem(trText(QStringLiteral("只读 (r)")), QStringLiteral("r"));
    rbacActionSelect_->addItem(trText(QStringLiteral("读写 (rw)")), QStringLiteral("rw"));
    rbacActionSelect_->addItem(trText(QStringLiteral("只写 (w)")), QStringLiteral("w"));

    rGrid->addWidget(new QLabel(trText(QStringLiteral("命名空间 ID")), rbacCard), 0, 0);
    rGrid->addWidget(rbacNsIdInput_, 0, 1);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("显示名称")), rbacCard), 0, 2);
    rGrid->addWidget(rbacNsNameInput_, 0, 3);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("说明")), rbacCard), 1, 0);
    rGrid->addWidget(rbacNsDescInput_, 1, 1, 1, 3);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("用户名")), rbacCard), 2, 0);
    rGrid->addWidget(rbacUserInput_, 2, 1);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("角色名")), rbacCard), 2, 2);
    rGrid->addWidget(rbacRoleInput_, 2, 3);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("资源表达式")), rbacCard), 3, 0);
    rGrid->addWidget(rbacResourceInput_, 3, 1);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("权限动作")), rbacCard), 3, 2);
    rGrid->addWidget(rbacActionSelect_, 3, 3);
    rLayout->addLayout(rGrid);

    auto *rBtns = new QHBoxLayout();
    rBtns->addStretch(1);
    auto *nsScriptBtn = makeBtn(trText(QStringLiteral("预览命名空间脚本")), rbacCard, QStringLiteral("nacosDbaPreviewNsBtn"));
    auto *rbacScriptBtn = makeBtn(trText(QStringLiteral("预览 RBAC 脚本")), rbacCard, QStringLiteral("nacosDbaPreviewRbacBtn"), true);
    connect(nsScriptBtn, &PushButton::clicked, this, [this] { previewNamespaceScript(); });
    connect(rbacScriptBtn, &PushButton::clicked, this, [this] { previewRbacScript(); });
    rBtns->addWidget(nsScriptBtn);
    rBtns->addWidget(rbacScriptBtn);
    rLayout->addLayout(rBtns);
    pageLayout->addWidget(rbacCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *NacosToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与脚本预览")), card);
    applyRelativeFont(title, 0, true);
    auto *copyBtn = makeBtn(trText(QStringLiteral("复制")), card);
    auto *clearBtn = makeBtn(trText(QStringLiteral("清空")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    header->addWidget(title);
    header->addStretch(1);
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("nacosDbaConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *NacosToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("nacosDbaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    cancelBtn_ = makeBtn(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    closeBtn_ = makeBtn(trText(QStringLiteral("关闭")), bar);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(footerStatus_, 1);
    layout->addWidget(cancelBtn_);
    layout->addWidget(closeBtn_);
    return bar;
}

void NacosToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        QFrame *card = cards_.at(i);
        if (!card)
            continue;
        styleCardPanel(card);
        if (auto *st = card->style()) {
            st->unpolish(card);
            st->polish(card);
        }
        card->update();
    }
}

void NacosToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int NacosToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString NacosToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void NacosToolsDialog::setDiffInputs(const QString &sourceNamespace,
                                     const QString &targetNamespace,
                                     const QString &groupName,
                                     const QString &dataId,
                                     const QString &sourceContent,
                                     const QString &targetContent) {
    if (diffSourceNsInput_) diffSourceNsInput_->setText(sourceNamespace);
    if (diffTargetNsInput_) diffTargetNsInput_->setText(targetNamespace);
    if (diffGroupInput_) diffGroupInput_->setText(groupName);
    if (diffDataIdInput_) diffDataIdInput_->setText(dataId);
    if (diffSourceContent_) diffSourceContent_->setPlainText(sourceContent);
    if (diffTargetContent_) diffTargetContent_->setPlainText(targetContent);
}

void NacosToolsDialog::setFormatInputs(const QString &namespaceId,
                                       const QString &groupName,
                                       const QString &dataId,
                                       const QString &content,
                                       const QString &sourceFormat,
                                       const QString &targetFormat,
                                       const QString &historyId) {
    if (fmtNsInput_) fmtNsInput_->setText(namespaceId);
    if (fmtGroupInput_) fmtGroupInput_->setText(groupName);
    if (fmtDataIdInput_) fmtDataIdInput_->setText(dataId);
    if (fmtContentInput_) fmtContentInput_->setPlainText(content);
    if (fmtSourceSelect_) {
        const int idx = fmtSourceSelect_->findData(sourceFormat.trimmed().toLower());
        if (idx >= 0) fmtSourceSelect_->setCurrentIndex(idx);
    }
    if (fmtTargetSelect_) {
        const int idx = fmtTargetSelect_->findData(targetFormat.trimmed().toLower());
        if (idx >= 0) fmtTargetSelect_->setCurrentIndex(idx);
    }
    if (fmtHistoryIdInput_) fmtHistoryIdInput_->setText(historyId);
}

void NacosToolsDialog::setServiceInputs(const QString &namespaceId,
                                        const QString &groupName,
                                        const QString &serviceName,
                                        const QString &rawInstancesJson) {
    if (svcNsInput_) svcNsInput_->setText(namespaceId);
    if (svcGroupInput_) svcGroupInput_->setText(groupName);
    if (svcNameInput_) svcNameInput_->setText(serviceName);
    if (svcInstancesJsonInput_) svcInstancesJsonInput_->setPlainText(rawInstancesJson);
}

void NacosToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void NacosToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void NacosToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void NacosToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const btns[] = {refreshStatusBtn_, diffLoadLiveBtn_, historyLoadLiveBtn_, svcLoadLiveBtn_};
    for (PushButton *btn : btns) {
        if (btn)
            btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void NacosToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void NacosToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<NacosToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<NacosToolsDialog> self(this);
    setBusy(true, taskLabel);
    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (!self.isNull())
                        self->finishWorkerWithError(trText(QStringLiteral("任务异常：%1")).arg(err));
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (!self.isNull())
                        self->finishWorkerWithError(trText(QStringLiteral("任务执行发生未知异常")));
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void NacosToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void NacosToolsDialog::previewText(const QString &title, const QString &body, const QString &statusMsg) {
    appendConsole(QStringLiteral("# %1\n%2").arg(title, body));
    setStatusMessage(statusMsg);
}

NacosConfigDiffReport NacosToolsDialog::buildCurrentDiffReport() const {
    NacosConfigSnapshot src;
    src.namespaceId = diffSourceNsInput_ ? diffSourceNsInput_->text().trimmed() : initialNamespace_;
    src.groupName = diffGroupInput_ ? diffGroupInput_->text().trimmed() : QStringLiteral("DEFAULT_GROUP");
    src.dataId = diffDataIdInput_ ? diffDataIdInput_->text().trimmed() : QStringLiteral("application.yaml");
    src.content = diffSourceContent_ ? diffSourceContent_->toPlainText() : QString{};
    src.type = diffTypeSelect_ ? diffTypeSelect_->currentData().toString() : QStringLiteral("yaml");

    QVector<NacosConfigSnapshot> srcList;
    if (!src.dataId.isEmpty() && !src.content.isEmpty())
        srcList.append(src);

    QVector<NacosConfigSnapshot> dstList;
    const QString dstText = diffTargetContent_ ? diffTargetContent_->toPlainText() : QString{};
    if (!src.dataId.isEmpty() && !dstText.isEmpty()) {
        NacosConfigSnapshot dst;
        dst.namespaceId = diffTargetNsInput_ ? diffTargetNsInput_->text().trimmed() : QStringLiteral("prod");
        dst.groupName = src.groupName;
        dst.dataId = src.dataId;
        dst.content = dstText;
        dst.type = src.type;
        dst.id = diffTargetIdInput_ ? diffTargetIdInput_->text().trimmed() : QString{};
        dst.modifyTime = diffTargetModifiedInput_ ? diffTargetModifiedInput_->text().trimmed() : QString{};
        dstList.append(dst);
    }
    return diffNacosConfigs(src.namespaceId, srcList,
                            diffTargetNsInput_ ? diffTargetNsInput_->text().trimmed() : QStringLiteral("prod"),
                            dstList);
}

NacosHistoryQueryOptions NacosToolsDialog::currentHistoryOptions() const {
    NacosHistoryQueryOptions opts;
    opts.namespaceId = fmtNsInput_ ? fmtNsInput_->text().trimmed() : initialNamespace_;
    opts.groupName = fmtGroupInput_ ? fmtGroupInput_->text().trimmed() : QStringLiteral("DEFAULT_GROUP");
    opts.dataId = fmtDataIdInput_ ? fmtDataIdInput_->text().trimmed() : initialDataId_;
    opts.historyId = fmtHistoryIdInput_ ? fmtHistoryIdInput_->text().trimmed() : QString{};
    opts.type = fmtSourceSelect_ ? fmtSourceSelect_->currentData().toString() : QStringLiteral("yaml");
    if (opts.type == QLatin1String("auto"))
        opts.type = QStringLiteral("text");
    opts.rollbackContent = fmtContentInput_ ? fmtContentInput_->toPlainText() : QString{};
    return opts;
}

NacosInstanceUpdateOptions NacosToolsDialog::currentInstanceUpdateOptions() const {
    NacosInstanceUpdateOptions opts;
    opts.namespaceId = svcNsInput_ ? svcNsInput_->text().trimmed() : initialNamespace_;
    opts.groupName = svcGroupInput_ ? svcGroupInput_->text().trimmed() : QStringLiteral("DEFAULT_GROUP");
    opts.serviceName = svcNameInput_ ? svcNameInput_->text().trimmed() : QString{};
    opts.clusterName = instClusterInput_ ? instClusterInput_->text().trimmed() : QStringLiteral("DEFAULT");
    opts.ip = instIpInput_ ? instIpInput_->text().trimmed() : QString{};
    opts.port = instPortSpin_ ? instPortSpin_->value() : 8080;
    opts.weight = instWeightSpin_ ? instWeightSpin_->value() : 1.0;
    opts.enabled = instEnabledCheck_ && instEnabledCheck_->isChecked();
    opts.ephemeral = instEphemeralCheck_ && instEphemeralCheck_->isChecked();
    return opts;
}

NacosRbacScriptOptions NacosToolsDialog::currentRbacOptions() const {
    NacosRbacScriptOptions opts;
    opts.namespaceId = rbacNsIdInput_ ? rbacNsIdInput_->text().trimmed() : initialNamespace_;
    opts.namespaceName = rbacNsNameInput_ ? rbacNsNameInput_->text().trimmed() : QString{};
    opts.namespaceDesc = rbacNsDescInput_ ? rbacNsDescInput_->text().trimmed() : QString{};
    opts.username = rbacUserInput_ ? rbacUserInput_->text().trimmed() : QString{};
    opts.roleName = rbacRoleInput_ ? rbacRoleInput_->text().trimmed() : QString{};
    opts.resourcePattern = rbacResourceInput_ ? rbacResourceInput_->text().trimmed() : QString{};
    opts.permissionAction = rbacActionSelect_ ? rbacActionSelect_->currentData().toString() : QStringLiteral("r");
    return opts;
}

void NacosToolsDialog::previewSyncCommands() {
    const NacosConfigDiffReport report = buildCurrentDiffReport();
    const bool includeDeletes = diffIncludeDeletesCheck_ && diffIncludeDeletesCheck_->isChecked();
    const QString json = formatNacosSyncCommandsJson(buildNacosSyncCommands(report, false, includeDeletes));
    previewText(QStringLiteral("Nacos sync commands JSON"), json,
                trText(QStringLiteral("已生成 Nacos 同步指令 JSON 预览")));
}

void NacosToolsDialog::previewSyncScript() {
    const NacosConfigDiffReport report = buildCurrentDiffReport();
    const bool includeDeletes = diffIncludeDeletesCheck_ && diffIncludeDeletesCheck_->isChecked();
    previewText(QStringLiteral("Nacos sync curl script"),
                buildNacosSyncCurlScript(profile_, report, includeDeletes),
                trText(QStringLiteral("已生成 Nacos 同步 curl 脚本预览")));
}

void NacosToolsDialog::previewValidateAndConvert() {
    onValidateConfig();
    onConvertConfig();
}

void NacosToolsDialog::previewHistoryCommand() {
    try {
        const auto opts = currentHistoryOptions();
        const QJsonObject cmd = opts.historyId.isEmpty()
            ? buildNacosHistoryCommand(opts)
            : buildNacosHistoryVersionCommand(opts);
        previewText(QStringLiteral("Nacos history command"),
                    QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Indented)),
                    trText(QStringLiteral("已生成历史版本查询指令预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void NacosToolsDialog::previewHistoryScript() {
    try {
        previewText(QStringLiteral("Nacos history curl script"),
                    buildNacosHistoryCurlScript(profile_, currentHistoryOptions()),
                    trText(QStringLiteral("已生成历史查询脚本预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void NacosToolsDialog::previewRollbackScript() {
    try {
        previewText(QStringLiteral("Nacos rollback curl script"),
                    buildNacosRollbackCurlScript(profile_, currentHistoryOptions()),
                    trText(QStringLiteral("已生成回滚脚本预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void NacosToolsDialog::previewListenerScript() {
    try {
        const QString ns = fmtNsInput_ ? fmtNsInput_->text().trimmed() : initialNamespace_;
        const QString group = fmtGroupInput_ ? fmtGroupInput_->text().trimmed() : QStringLiteral("DEFAULT_GROUP");
        const QString dataId = fmtDataIdInput_ ? fmtDataIdInput_->text().trimmed() : initialDataId_;
        const QString content = fmtContentInput_ ? fmtContentInput_->toPlainText() : QString{};
        previewText(QStringLiteral("Nacos listener MD5 script"),
                    buildNacosListenerInspectCurlScript(profile_, ns, group, dataId, content),
                    trText(QStringLiteral("已生成监听客户端检查脚本预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void NacosToolsDialog::previewInstanceListScript() {
    try {
        previewText(QStringLiteral("Nacos instance list script"),
                    buildNacosInstanceListCurlScript(profile_,
                                                     svcNsInput_->text().trimmed(),
                                                     svcGroupInput_->text().trimmed(),
                                                     svcNameInput_->text().trimmed(),
                                                     svcHealthyOnlyCheck_ && svcHealthyOnlyCheck_->isChecked()),
                    trText(QStringLiteral("已生成实例列表查询脚本预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void NacosToolsDialog::previewInstanceUpdateScript() {
    try {
        previewText(QStringLiteral("Nacos instance update script"),
                    buildNacosInstanceUpdateCurlScript(profile_, currentInstanceUpdateOptions()),
                    trText(QStringLiteral("已生成实例上下线 / 权重变更脚本预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void NacosToolsDialog::previewClusterHealthScript() {
    previewText(QStringLiteral("Nacos cluster & Raft health script"),
                buildNacosClusterHealthScript(profile_, clusterIncludeV2Check_ && clusterIncludeV2Check_->isChecked()),
                trText(QStringLiteral("已生成集群健康巡检脚本预览")));
}

void NacosToolsDialog::previewNamespaceScript() {
    previewText(QStringLiteral("Nacos namespace maintenance script"),
                buildNacosNamespaceMaintenanceScript(profile_, currentRbacOptions()),
                trText(QStringLiteral("已生成命名空间维护脚本预览")));
}

void NacosToolsDialog::previewRbacScript() {
    previewText(QStringLiteral("Nacos RBAC maintenance script"),
                buildNacosRbacMaintenanceScript(profile_, currentRbacOptions()),
                trText(QStringLiteral("已生成 RBAC 权限维护脚本预览")));
}

void NacosToolsDialog::onRefreshServerState() {
    const ConnectionProfile prof = profile_;
    const QJsonObject cmd{{QStringLiteral("operation"), QStringLiteral("info")}};
    startWorker(trText(QStringLiteral("正在检查 Nacos 服务状态")),
                [prof, cmd](const Cancellation &cancel, QPointer<NacosToolsDialog> self) {
        const QueryResult res = nacosDbaExecuteCommand(prof, cmd, cancel, {16, 1024 * 1024, 8192});
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res] {
            if (self.isNull())
                return;
            if (res.cancelled) {
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(trText(QStringLiteral("操作已取消")));
            } else if (!res.error.isEmpty()) {
                self->finishWorkerWithError(res.error);
                return;
            } else {
                self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                const QString summary = res.rows.isEmpty()
                    ? trText(QStringLiteral("Nacos 服务在线"))
                    : trText(QStringLiteral("Nacos 在线（返回 %1 行，耗时 %2 ms）"))
                          .arg(int(res.rows.size())).arg(res.elapsedMs);
                self->appendConsole(summary);
                self->setStatusMessage(summary);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void NacosToolsDialog::onCompareConfigs() {
    const NacosConfigDiffReport report = buildCurrentDiffReport();
    populateDiffTable(report);
    const QString summary = trText(QStringLiteral("对比完成：新增 %1，修改 %2，仅目标 %3，一致 %4"))
                                .arg(report.addedCount).arg(report.modifiedCount)
                                .arg(report.removedCount).arg(report.unchangedCount);
    if (diffSummaryLabel_)
        diffSummaryLabel_->setText(summary);
    for (int i = 0; i < int(report.entries.size()); ++i) {
        if (report.entries.at(i).kind != NacosDiffKind::Unchanged)
            appendConsole(formatNacosUnifiedDiff(report.entries.at(i)));
    }
    setStatusMessage(summary);
}

void NacosToolsDialog::onLoadLiveDiffConfigs() {
    const ConnectionProfile prof = profile_;
    const QString srcNs = diffSourceNsInput_ ? diffSourceNsInput_->text().trimmed() : initialNamespace_;
    const QString dstNs = diffTargetNsInput_ ? diffTargetNsInput_->text().trimmed() : QStringLiteral("prod");
    startWorker(trText(QStringLiteral("正在读取源 / 目标命名空间配置列表")),
                [prof, srcNs, dstNs](const Cancellation &cancel, QPointer<NacosToolsDialog> self) {
        const QJsonObject srcCmd{
            {QStringLiteral("operation"), QStringLiteral("configs")},
            {QStringLiteral("namespaceId"), srcNs.isEmpty() ? QStringLiteral("public") : srcNs},
            {QStringLiteral("pageNo"), 1},
            {QStringLiteral("pageSize"), 200}
        };
        const QJsonObject dstCmd{
            {QStringLiteral("operation"), QStringLiteral("configs")},
            {QStringLiteral("namespaceId"), dstNs.isEmpty() ? QStringLiteral("public") : dstNs},
            {QStringLiteral("pageNo"), 1},
            {QStringLiteral("pageSize"), 200}
        };
        const QueryResult srcRes = nacosDbaExecuteCommand(prof, srcCmd, cancel, {200, 4 * 1024 * 1024, 65536});
        const QueryResult dstRes = srcRes.cancelled ? QueryResult{}
            : nacosDbaExecuteCommand(prof, dstCmd, cancel, {200, 4 * 1024 * 1024, 65536});
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, srcNs, dstNs, srcRes, dstRes] {
            if (self.isNull())
                return;
            if (!srcRes.error.isEmpty()) {
                self->finishWorkerWithError(srcRes.error);
                return;
            }
            if (!dstRes.error.isEmpty()) {
                self->finishWorkerWithError(dstRes.error);
                return;
            }
            const auto report = diffNacosConfigs(srcNs, parseNacosConfigListResult(srcRes, srcNs),
                                                 dstNs, parseNacosConfigListResult(dstRes, dstNs));
            self->populateDiffTable(report);
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            const QString msg = trText(QStringLiteral("已读取线上列表：源 %1 项 / 目标 %2 项（结构对比）"))
                                    .arg(int(srcRes.rows.size())).arg(int(dstRes.rows.size()));
            if (self->diffSummaryLabel_)
                self->diffSummaryLabel_->setText(msg);
            self->setStatusMessage(msg);
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void NacosToolsDialog::onValidateConfig() {
    const QString text = fmtContentInput_ ? fmtContentInput_->toPlainText() : QString{};
    const auto fmt = nacosFormatFromString(fmtSourceSelect_ ? fmtSourceSelect_->currentData().toString() : QStringLiteral("auto"));
    const NacosValidationResult vr = validateNacosConfigContent(text, fmt);
    if (fmtResultLabel_)
        fmtResultLabel_->setText(vr.reason);
    previewText(QStringLiteral("Format validation (%1)").arg(nacosFormatKey(vr.detectedFormat)),
                vr.reason, vr.reason);
    if (!vr.valid)
        setStatusMessage(vr.reason, QStringLiteral("danger"));
}

void NacosToolsDialog::onConvertConfig() {
    const QString text = fmtContentInput_ ? fmtContentInput_->toPlainText() : QString{};
    const auto srcFmt = nacosFormatFromString(fmtSourceSelect_ ? fmtSourceSelect_->currentData().toString() : QStringLiteral("auto"));
    const auto dstFmt = nacosFormatFromString(fmtTargetSelect_ ? fmtTargetSelect_->currentData().toString() : QStringLiteral("yaml"));
    const NacosConversionResult conv = convertNacosConfigFormat(text, srcFmt, dstFmt);
    if (!conv.ok) {
        if (fmtResultLabel_)
            fmtResultLabel_->setText(conv.reason);
        setStatusMessage(conv.reason, QStringLiteral("danger"));
        appendConsole(conv.reason);
        return;
    }
    if (fmtResultLabel_)
        fmtResultLabel_->setText(conv.reason);
    previewText(QStringLiteral("Converted to %1").arg(nacosFormatKey(dstFmt)), conv.output, conv.reason);
}

void NacosToolsDialog::onLoadLiveHistory() {
    try {
        const auto cmd = buildNacosHistoryCommand(currentHistoryOptions());
        const ConnectionProfile prof = profile_;
        startWorker(trText(QStringLiteral("正在查询配置历史版本")),
                    [prof, cmd](const Cancellation &cancel, QPointer<NacosToolsDialog> self) {
            const QueryResult res = nacosDbaExecuteCommand(prof, cmd, cancel, {100, 2 * 1024 * 1024, 16384});
            if (self.isNull())
                return;
            QMetaObject::invokeMethod(self.data(), [self, res] {
                if (self.isNull())
                    return;
                if (!res.error.isEmpty()) {
                    self->finishWorkerWithError(res.error);
                    return;
                }
                const QString msg = trText(QStringLiteral("已查询到 %1 条历史记录")).arg(int(res.rows.size()));
                self->appendConsole(msg);
                self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                self->setStatusMessage(msg);
                self->setBusy(false);
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void NacosToolsDialog::onCheckListeners() {
    const QString content = fmtContentInput_ ? fmtContentInput_->toPlainText() : QString{};
    const QString raw = listenerInput_ ? listenerInput_->toPlainText() : QString{};
    const auto report = analyzeNacosListenerMd5(content, raw);
    populateListenersTable(report);
    const QString summary = trText(QStringLiteral("本地 MD5：%1  ·  客户端 %2 个（一致 %3，漂移 %4）"))
                                .arg(report.localMd5)
                                .arg(report.totalClients)
                                .arg(report.consistentClients)
                                .arg(report.inconsistentClients);
    if (listenerSummaryLabel_)
        listenerSummaryLabel_->setText(summary);
    setStatusMessage(summary, report.inconsistentClients > 0 ? QStringLiteral("warning") : QString{});
}

void NacosToolsDialog::onInspectServiceHealth() {
    const QString svcName = svcNameInput_ ? svcNameInput_->text().trimmed() : QString{};
    const QString group = svcGroupInput_ ? svcGroupInput_->text().trimmed() : QStringLiteral("DEFAULT_GROUP");
    const QString raw = svcInstancesJsonInput_ ? svcInstancesJsonInput_->toPlainText() : QString{};
    const auto instances = parseNacosInstances(raw);
    const auto report = analyzeNacosServiceHealth(svcName, group, instances);
    populateInstancesTable(report);
    QString summary = trText(QStringLiteral("实例总数：%1  ·  健康：%2  ·  异常：%3  ·  禁用：%4  ·  零权重：%5  ·  临时/持久：%6/%7"))
                          .arg(report.totalCount).arg(report.healthyCount).arg(report.unhealthyCount)
                          .arg(report.disabledCount).arg(report.zeroWeightCount)
                          .arg(report.ephemeralCount).arg(report.persistentCount);
    if (!report.warnings.isEmpty())
        summary = trText(QStringLiteral("%1  ·  告警：%2")).arg(summary, report.warnings.join(QStringLiteral("；")));
    if (svcHealthSummaryLabel_)
        svcHealthSummaryLabel_->setText(summary);
    appendConsole(summary);
    setStatusMessage(summary, report.unhealthyCount > 0 || report.hasClusterSkew ? QStringLiteral("warning") : QString{});
}

void NacosToolsDialog::onLoadLiveServices() {
    const ConnectionProfile prof = profile_;
    const QString ns = svcNsInput_ ? svcNsInput_->text().trimmed() : initialNamespace_;
    const QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("services")},
        {QStringLiteral("namespaceId"), ns.isEmpty() ? QStringLiteral("public") : ns},
        {QStringLiteral("pageNo"), 1},
        {QStringLiteral("pageSize"), 100}
    };
    startWorker(trText(QStringLiteral("正在读取线上服务列表")),
                [prof, cmd](const Cancellation &cancel, QPointer<NacosToolsDialog> self) {
        const QueryResult res = nacosDbaExecuteCommand(prof, cmd, cancel, {100, 2 * 1024 * 1024, 16384});
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res] {
            if (self.isNull())
                return;
            if (!res.error.isEmpty()) {
                self->finishWorkerWithError(res.error);
                return;
            }
            const QString msg = trText(QStringLiteral("已读取 %1 个服务")).arg(int(res.rows.size()));
            self->appendConsole(msg);
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setStatusMessage(msg);
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void NacosToolsDialog::onParseClusterNodes() {
    const auto nodes = parseNacosClusterNodes(clusterNodesJsonInput_ ? clusterNodesJsonInput_->toPlainText() : QString{});
    populateClusterNodesTable(nodes);
    int upCount = 0;
    for (int i = 0; i < int(nodes.size()); ++i)
        upCount += nodes.at(i).healthy ? 1 : 0;
    const QString msg = trText(QStringLiteral("集群节点总数：%1  ·  UP：%2  ·  异常：%3"))
                            .arg(int(nodes.size())).arg(upCount).arg(int(nodes.size()) - upCount);
    if (clusterSummaryLabel_)
        clusterSummaryLabel_->setText(msg);
    setStatusMessage(msg, upCount < int(nodes.size()) ? QStringLiteral("warning") : QString{});
}

void NacosToolsDialog::populateDiffTable(const NacosConfigDiffReport &report) {
    if (!diffTable_)
        return;
    diffTable_->setRowCount(int(report.entries.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter
    };
    for (int r = 0; r < int(report.entries.size()); ++r) {
        const auto &e = report.entries.at(r);
        setRowValues(diffTable_, r, QStringList{
            diffKindLabel(e.kind), e.groupName, e.dataId,
            e.sourceMd5.left(8), e.targetMd5.left(8),
            QStringLiteral("+%1 / -%2").arg(e.addedLines).arg(e.removedLines)
        }, aligns);
    }
}

void NacosToolsDialog::populateListenersTable(const NacosListenerConsistencyReport &report) {
    if (!listenerTable_)
        return;
    listenerTable_->setRowCount(int(report.clients.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter
    };
    for (int r = 0; r < int(report.clients.size()); ++r) {
        const auto &c = report.clients.at(r);
        setRowValues(listenerTable_, r, QStringList{c.clientIp, c.reportedMd5, c.status}, aligns);
    }
}

void NacosToolsDialog::populateInstancesTable(const NacosServiceHealthReport &report) {
    if (!svcInstancesTable_)
        return;
    svcInstancesTable_->setRowCount(int(report.instances.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignCenter, Qt::AlignCenter
    };
    for (int r = 0; r < int(report.instances.size()); ++r) {
        const auto &inst = report.instances.at(r);
        setRowValues(svcInstancesTable_, r, QStringList{
            inst.clusterName, inst.ip, QString::number(inst.port),
            QString::number(inst.weight, 'f', 2), yn(inst.healthy), yn(inst.enabled), yn(inst.ephemeral)
        }, aligns);
    }
}

void NacosToolsDialog::populateClusterNodesTable(const QVector<NacosClusterNodeInfo> &nodes) {
    if (!clusterNodesTable_)
        return;
    clusterNodesTable_->setRowCount(int(nodes.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter
    };
    for (int r = 0; r < int(nodes.size()); ++r) {
        const auto &n = nodes.at(r);
        setRowValues(clusterNodesTable_, r, QStringList{n.address, n.state, n.raftRole, n.version}, aligns);
    }
}

} // namespace quesail::ui
