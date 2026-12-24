// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "apollo_tools_dialog.hpp"

#include "quesail/apollo_commands.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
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
    layout->setContentsMargins(16, 14, 16, 14);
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

MultiLineInput *makeCodeArea(const QString &placeholder, QWidget *parent, int minHeight, const QString &objName = {}) {
    auto *area = new MultiLineInput(parent);
    if (!objName.isEmpty())
        area->setObjectName(objName);
    area->setPlaceholderText(placeholder);
    area->setMinimumHeight(minHeight);
    area->setProperty("i18nSkip", true);
    area->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    return area;
}

Select *makeEnvSelect(QWidget *parent, const QString &defaultEnv, const QString &objName = {}) {
    auto *sel = new Select(parent);
    if (!objName.isEmpty()) sel->setObjectName(objName);
    const QStringList envs{QStringLiteral("DEV"), QStringLiteral("FAT"), QStringLiteral("UAT"), QStringLiteral("PRO"), QStringLiteral("LOCAL")};
    for (int i = 0; i < int(envs.size()); ++i) sel->addItem(envs.at(i), envs.at(i));
    const int idx = sel->findData(defaultEnv);
    sel->setCurrentIndex(idx >= 0 ? idx : 0);
    return sel;
}

Select *makeFormatSelect(QWidget *parent, ApolloConfigFormat defaultFmt, const QString &objName = {}) {
    auto *sel = new Select(parent);
    if (!objName.isEmpty()) sel->setObjectName(objName);
    sel->addItem(QStringLiteral("properties"), QStringLiteral("properties"));
    sel->addItem(QStringLiteral("yaml"), QStringLiteral("yaml"));
    sel->addItem(QStringLiteral("json"), QStringLiteral("json"));
    const int idx = sel->findData(apolloFormatKey(defaultFmt));
    sel->setCurrentIndex(idx >= 0 ? idx : 0);
    return sel;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        auto *item = new QTableWidgetItem(values.at(c));
        item->setTextAlignment(c < int(aligns.size()) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter));
        table->setItem(row, c, item);
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString name = profile.name.trimmed().isEmpty() ? QStringLiteral("Apollo") : profile.name.trimmed();
    const QString base = apolloNormalizeBaseUrl(profile);
    const QString mode = profile.readOnly ? trText(QStringLiteral("只读")) : trText(QStringLiteral("可写"));
    return QStringLiteral("%1  ·  %2  ·  %3").arg(name, base, mode);
}

QString diffKindLabel(ApolloDiffKind kind) {
    switch (kind) {
    case ApolloDiffKind::Added: return trText(QStringLiteral("新增"));
    case ApolloDiffKind::Modified: return trText(QStringLiteral("修改"));
    case ApolloDiffKind::Deleted: return trText(QStringLiteral("删除"));
    case ApolloDiffKind::Unchanged: return trText(QStringLiteral("未变更"));
    }
    return {};
}

QString jsonPretty(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
}

void updateBadge(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    badge->setText(text);
    badge->setProperty("badgeKind", kind);
    if (auto *st = badge->style()) {
        st->unpolish(badge);
        st->polish(badge);
    }
}

QString queryRowsToItemsJson(const QueryResult &res) {
    QJsonArray arr;
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto &row = res.rows.at(i);
        QJsonObject obj;
        obj.insert(QStringLiteral("key"), row.value(0).toString());
        obj.insert(QStringLiteral("value"), row.value(1).toString());
        obj.insert(QStringLiteral("comment"), row.value(2).toString());
        obj.insert(QStringLiteral("dataChangeLastModifiedBy"), row.value(3).toString());
        obj.insert(QStringLiteral("dataChangeLastModifiedTime"), row.value(4).toString());
        arr.append(obj);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
}

QString queryRowsToInstancesJson(const QueryResult &res) {
    QJsonArray arr;
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto &row = res.rows.at(i);
        QJsonObject obj;
        obj.insert(QStringLiteral("ip"), row.value(0).toString());
        obj.insert(QStringLiteral("dataCenter"), row.value(1).toString());
        obj.insert(QStringLiteral("clusterName"), row.value(2).toString());
        obj.insert(QStringLiteral("releaseKey"), row.value(3).toString());
        obj.insert(QStringLiteral("namespaceName"), row.value(4).toString());
        obj.insert(QStringLiteral("id"), row.value(5).toString());
        arr.append(obj);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
}

} // namespace

ApolloToolsDialog::ApolloToolsDialog(const ConnectionProfile &profile,
                                     QWidget *parent,
                                     int initialTab,
                                     const QString &initialAppId,
                                     const QString &initialNamespace)
    : Dialog(parent),
      profile_(profile),
      initialAppId_(initialAppId.trimmed()),
      initialNamespace_(initialNamespace.trimmed()) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("apolloToolsDialog"));
    setWindowTitle(trText(QStringLiteral("Apollo 配置中心工具箱")));
    resize(1040, 720);
    setMinimumSize(860, 580);
    buildUi(initialTab);
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

ApolloToolsDialog::~ApolloToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void ApolloToolsDialog::buildUi(int initialTab) {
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
    sidebar_->setObjectName(QStringLiteral("apolloToolsSidebar"));
    sidebar_->setFixedWidth(192);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("命名空间与草稿 Diff")),
        trText(QStringLiteral("跨环境同步与格式校验")),
        trText(QStringLiteral("发布、灰度与回滚")),
        trText(QStringLiteral("客户端实例与运维"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("apolloToolsPages"));
    pages_->addWidget(buildDraftDiffPage());
    pages_->addWidget(buildSyncFormatPage());
    pages_->addWidget(buildReleaseGrayPage());
    pages_->addWidget(buildInstancesOpsPage());
    topLayout->addWidget(pages_, 1);

    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    const int clampedTab = (initialTab >= 0 && initialTab < pages_->count()) ? initialTab : 0;
    sidebar_->setCurrentRow(clampedTab);
    pages_->setCurrentIndex(clampedTab);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{510, 150});
    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *ApolloToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *ApolloToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *ApolloToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *ApolloToolsDialog::buildHeaderCard() {
    auto *card = makeCard(this);
    auto *layout = new QHBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);

    auto *iconLabel = new QLabel(card);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setPixmap(databaseIcon(profile_.driver).pixmap(28, 28));
    layout->addWidget(iconLabel);

    auto *col = new QVBoxLayout();
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(2);
    auto *title = new QLabel(trText(QStringLiteral("Apollo 配置中心工具箱")), card);
    applyRelativeFont(title, 3, true);
    col->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    col->addWidget(subtitle);
    layout->addLayout(col, 1);

    engineBadge_ = makeBadgeLabel(QStringLiteral("Apollo OpenAPI v1"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("apolloEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("apolloStatusBadge"));
    refreshStatusBtn_ = makeBtn(trText(QStringLiteral("探测连接")), card, QStringLiteral("apolloProbeBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });

    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *ApolloToolsDialog::buildDraftDiffPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(2, 2, 6, 2);
    pageLayout->setSpacing(10);

    auto *scopeCard = makeCard(container);
    auto *sLayout = makeCardLayout(scopeCard, trText(QStringLiteral("目标作用域")));
    auto *form = new QFormLayout();
    form->setSpacing(8);

    const QString defaultApp = initialAppId_.isEmpty() ? profile_.database.trimmed() : initialAppId_;
    const QString defaultNs = initialNamespace_.isEmpty() ? QStringLiteral("application") : initialNamespace_;
    const QString defaultOp = profile_.user.trimmed().isEmpty() ? QStringLiteral("apollo") : profile_.user.trimmed();

    appIdInput_ = makeField(QStringLiteral("my-service"), scopeCard, defaultApp, QStringLiteral("apolloAppIdInput"));
    envSelect_ = makeEnvSelect(scopeCard, QStringLiteral("DEV"), QStringLiteral("apolloEnvSelect"));
    clusterInput_ = makeField(QStringLiteral("default"), scopeCard, QStringLiteral("default"), QStringLiteral("apolloClusterInput"));
    namespaceInput_ = makeField(QStringLiteral("application"), scopeCard, defaultNs, QStringLiteral("apolloNamespaceInput"));
    operatorInput_ = makeField(QStringLiteral("apollo"), scopeCard, defaultOp, QStringLiteral("apolloOperatorInput"));

    auto *row1 = new QHBoxLayout();
    row1->addWidget(appIdInput_, 2);
    row1->addWidget(envSelect_, 1);
    row1->addWidget(clusterInput_, 1);
    form->addRow(trText(QStringLiteral("AppId / 环境 / 集群")), row1);

    auto *row2 = new QHBoxLayout();
    row2->addWidget(namespaceInput_, 2);
    row2->addWidget(operatorInput_, 1);
    form->addRow(trText(QStringLiteral("命名空间 / 操作人")), row2);
    sLayout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    loadItemsBtn_ = makeBtn(trText(QStringLiteral("读取配置项")), scopeCard, QStringLiteral("apolloLoadItemsBtn"), true);
    loadLatestRelBtn_ = makeBtn(trText(QStringLiteral("读取最新发布")), scopeCard, QStringLiteral("apolloLoadLatestRelBtn"));
    loadAllRelBtn_ = makeBtn(trText(QStringLiteral("发布历史")), scopeCard, QStringLiteral("apolloLoadAllRelBtn"));
    auto *previewItemsBtn = makeBtn(trText(QStringLiteral("预览查询命令")), scopeCard, QStringLiteral("apolloPreviewItemsBtn"));
    connect(loadItemsBtn_, &PushButton::clicked, this, [this] { onLoadNamespaceItems(); });
    connect(loadLatestRelBtn_, &PushButton::clicked, this, [this] { onLoadLatestRelease(); });
    connect(loadAllRelBtn_, &PushButton::clicked, this, [this] { onLoadAllReleases(); });
    connect(previewItemsBtn, &PushButton::clicked, this, [this] { previewNamespaceItemsCommand(); });
    btnRow->addWidget(loadItemsBtn_);
    btnRow->addWidget(loadLatestRelBtn_);
    btnRow->addWidget(loadAllRelBtn_);
    btnRow->addStretch(1);
    btnRow->addWidget(previewItemsBtn);
    sLayout->addLayout(btnRow);
    pageLayout->addWidget(scopeCard);

    auto *diffCard = makeCard(container);
    auto *dLayout = makeCardLayout(diffCard, trText(QStringLiteral("草稿与已发布版本 Diff")));
    auto *editors = new QHBoxLayout();
    editors->setSpacing(10);

    auto *leftCol = new QVBoxLayout();
    leftCol->addWidget(new QLabel(trText(QStringLiteral("当前草稿配置项 JSON")), diffCard));
    draftJsonInput_ = makeCodeArea(QStringLiteral("[{\"key\":\"server.port\",\"value\":\"8080\"}]"),
                                   diffCard, 110, QStringLiteral("apolloDraftJsonInput"));
    leftCol->addWidget(draftJsonInput_);
    editors->addLayout(leftCol, 1);

    auto *rightCol = new QVBoxLayout();
    rightCol->addWidget(new QLabel(trText(QStringLiteral("已发布版本 JSON（release.configurations）")), diffCard));
    publishedJsonInput_ = makeCodeArea(QStringLiteral("{\"configurations\":{\"server.port\":\"8080\"}}"),
                                       diffCard, 110, QStringLiteral("apolloPublishedJsonInput"));
    rightCol->addWidget(publishedJsonInput_);
    editors->addLayout(rightCol, 1);
    dLayout->addLayout(editors);

    auto *diffBar = new QHBoxLayout();
    diffSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未执行对比")), diffCard);
    diffSummaryLabel_->setProperty("muted", true);
    auto *calcDiffBtn = makeBtn(trText(QStringLiteral("计算草稿 Diff")), diffCard, QStringLiteral("apolloCalcDiffBtn"), true);
    connect(calcDiffBtn, &PushButton::clicked, this, [this] { previewDraftDiff(); });
    diffBar->addWidget(diffSummaryLabel_, 1);
    diffBar->addWidget(calcDiffBtn);
    dLayout->addLayout(diffBar);

    diffTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("变更")), trText(QStringLiteral("Key")), trText(QStringLiteral("已发布值")),
                    trText(QStringLiteral("草稿值")), trText(QStringLiteral("备注"))},
        QVector<int>{72, 200, 180, 180, 120}, QStringLiteral("apolloDiffTable"), diffCard);
    diffTable_->setMinimumHeight(150);
    dLayout->addWidget(diffTable_);
    pageLayout->addWidget(diffCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ApolloToolsDialog::buildSyncFormatPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(2, 2, 6, 2);
    pageLayout->setSpacing(10);

    auto *syncCard = makeCard(container);
    auto *syLayout = makeCardLayout(syncCard, trText(QStringLiteral("跨环境配置同步规划（DEV → FAT → UAT → PRO）")));

    auto *targetRow = new QHBoxLayout();
    targetEnvSelect_ = makeEnvSelect(syncCard, QStringLiteral("PRO"), QStringLiteral("apolloTargetEnvSelect"));
    targetClusterInput_ = makeField(QStringLiteral("default"), syncCard, QStringLiteral("default"), QStringLiteral("apolloTargetClusterInput"));
    targetNamespaceInput_ = makeField(QStringLiteral("application"), syncCard, QStringLiteral("application"), QStringLiteral("apolloTargetNamespaceInput"));
    syncDeleteCheck_ = new CheckBox(trText(QStringLiteral("包含目标端多余项删除")), syncCard);
    targetRow->addWidget(new QLabel(trText(QStringLiteral("目标环境")), syncCard));
    targetRow->addWidget(targetEnvSelect_);
    targetRow->addWidget(new QLabel(trText(QStringLiteral("集群")), syncCard));
    targetRow->addWidget(targetClusterInput_);
    targetRow->addWidget(new QLabel(trText(QStringLiteral("命名空间")), syncCard));
    targetRow->addWidget(targetNamespaceInput_);
    targetRow->addWidget(syncDeleteCheck_);
    syLayout->addLayout(targetRow);

    auto *syncEditors = new QHBoxLayout();
    syncEditors->setSpacing(10);
    auto *srcCol = new QVBoxLayout();
    srcCol->addWidget(new QLabel(trText(QStringLiteral("源环境配置项 JSON")), syncCard));
    syncSourceInput_ = makeCodeArea(QStringLiteral("[{\"key\":\"timeout.ms\",\"value\":\"3000\"}]"),
                                    syncCard, 90, QStringLiteral("apolloSyncSourceInput"));
    srcCol->addWidget(syncSourceInput_);
    syncEditors->addLayout(srcCol, 1);

    auto *dstCol = new QVBoxLayout();
    dstCol->addWidget(new QLabel(trText(QStringLiteral("目标环境配置项 JSON")), syncCard));
    syncTargetInput_ = makeCodeArea(QStringLiteral("[{\"key\":\"timeout.ms\",\"value\":\"1000\"}]"),
                                    syncCard, 90, QStringLiteral("apolloSyncTargetInput"));
    dstCol->addWidget(syncTargetInput_);
    syncEditors->addLayout(dstCol, 1);
    syLayout->addLayout(syncEditors);

    auto *syncBtnRow = new QHBoxLayout();
    syncSummaryLabel_ = new QLabel(trText(QStringLiteral("未生成同步计划")), syncCard);
    syncSummaryLabel_->setProperty("muted", true);
    auto *planCmdBtn = makeBtn(trText(QStringLiteral("生成同步命令")), syncCard, QStringLiteral("apolloSyncCmdBtn"), true);
    auto *planCurlBtn = makeBtn(trText(QStringLiteral("预览同步 curl")), syncCard, QStringLiteral("apolloSyncCurlBtn"));
    connect(planCmdBtn, &PushButton::clicked, this, [this] { previewSyncCommands(); });
    connect(planCurlBtn, &PushButton::clicked, this, [this] { previewSyncScript(); });
    syncBtnRow->addWidget(syncSummaryLabel_, 1);
    syncBtnRow->addWidget(planCmdBtn);
    syncBtnRow->addWidget(planCurlBtn);
    syLayout->addLayout(syncBtnRow);

    syncDiffTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("动作")), trText(QStringLiteral("Key")), trText(QStringLiteral("目标当前值")),
                    trText(QStringLiteral("源环境新值")), trText(QStringLiteral("备注"))},
        QVector<int>{72, 200, 180, 180, 120}, QStringLiteral("apolloSyncDiffTable"), syncCard);
    syncDiffTable_->setMinimumHeight(120);
    syLayout->addWidget(syncDiffTable_);
    pageLayout->addWidget(syncCard);

    auto *fmtCard = makeCard(container);
    auto *fLayout = makeCardLayout(fmtCard, trText(QStringLiteral("配置格式校验与转换（properties / yaml / json）")));
    auto *fmtBar = new QHBoxLayout();
    formatFromSelect_ = makeFormatSelect(fmtCard, ApolloConfigFormat::Properties, QStringLiteral("apolloFormatFromSelect"));
    formatToSelect_ = makeFormatSelect(fmtCard, ApolloConfigFormat::Yaml, QStringLiteral("apolloFormatToSelect"));
    auto *validateBtn = makeBtn(trText(QStringLiteral("校验语法")), fmtCard, QStringLiteral("apolloValidateFmtBtn"));
    auto *convertBtn = makeBtn(trText(QStringLiteral("执行转换")), fmtCard, QStringLiteral("apolloConvertFmtBtn"), true);
    connect(validateBtn, &PushButton::clicked, this, [this] { previewFormatValidation(); });
    connect(convertBtn, &PushButton::clicked, this, [this] { previewFormatConversion(); });
    fmtBar->addWidget(new QLabel(trText(QStringLiteral("源格式")), fmtCard));
    fmtBar->addWidget(formatFromSelect_);
    fmtBar->addWidget(new QLabel(trText(QStringLiteral("目标格式")), fmtCard));
    fmtBar->addWidget(formatToSelect_);
    fmtBar->addStretch(1);
    fmtBar->addWidget(validateBtn);
    fmtBar->addWidget(convertBtn);
    fLayout->addLayout(fmtBar);

    auto *fmtEditors = new QHBoxLayout();
    fmtEditors->setSpacing(10);
    formatInput_ = makeCodeArea(QStringLiteral("server.port=8080\nspring.application.name=demo"),
                                fmtCard, 110, QStringLiteral("apolloFormatInput"));
    formatOutput_ = makeCodeArea(QString{}, fmtCard, 110, QStringLiteral("apolloFormatOutput"));
    formatOutput_->setReadOnly(true);
    fmtEditors->addWidget(formatInput_, 1);
    fmtEditors->addWidget(formatOutput_, 1);
    fLayout->addLayout(fmtEditors);

    formatStatusLabel_ = new QLabel(trText(QStringLiteral("等待校验或转换")), fmtCard);
    formatStatusLabel_->setProperty("muted", true);
    fLayout->addWidget(formatStatusLabel_);
    pageLayout->addWidget(fmtCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ApolloToolsDialog::buildReleaseGrayPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(2, 2, 6, 2);
    pageLayout->setSpacing(10);

    auto *pubCard = makeCard(container);
    auto *pLayout = makeCardLayout(pubCard, trText(QStringLiteral("正式发布")));
    auto *pubForm = new QFormLayout();
    pubForm->setSpacing(8);
    releaseTitleInput_ = makeField(QStringLiteral("2026-12-24 release"), pubCard, {}, QStringLiteral("apolloReleaseTitleInput"));
    releaseCommentInput_ = makeField(trText(QStringLiteral("变更说明")), pubCard, {}, QStringLiteral("apolloReleaseCommentInput"));
    emergencyPublishCheck_ = new CheckBox(trText(QStringLiteral("紧急发布（isEmergencyPublish）")), pubCard);
    pubForm->addRow(trText(QStringLiteral("发布标题")), releaseTitleInput_);
    pubForm->addRow(trText(QStringLiteral("发布说明")), releaseCommentInput_);
    pubForm->addRow(trText(QStringLiteral("发布策略")), emergencyPublishCheck_);
    pLayout->addLayout(pubForm);

    auto *pubBtns = new QHBoxLayout();
    pubBtns->addStretch(1);
    auto *prevPubCmd = makeBtn(trText(QStringLiteral("预览发布命令")), pubCard, QStringLiteral("apolloPreviewPubCmdBtn"));
    auto *prevPubCurl = makeBtn(trText(QStringLiteral("预览发布 curl")), pubCard, QStringLiteral("apolloPreviewPubCurlBtn"));
    publishExecBtn_ = makeBtn(trText(QStringLiteral("执行发布")), pubCard, QStringLiteral("apolloExecPubBtn"), true);
    publishExecBtn_->setEnabled(!profile_.readOnly);
    connect(prevPubCmd, &PushButton::clicked, this, [this] { previewPublishCommand(); });
    connect(prevPubCurl, &PushButton::clicked, this, [this] { previewPublishScript(); });
    connect(publishExecBtn_, &PushButton::clicked, this, [this] { onExecutePublish(); });
    pubBtns->addWidget(prevPubCmd);
    pubBtns->addWidget(prevPubCurl);
    pubBtns->addWidget(publishExecBtn_);
    pLayout->addLayout(pubBtns);
    pageLayout->addWidget(pubCard);

    auto *grayCard = makeCard(container);
    auto *gLayout = makeCardLayout(grayCard, trText(QStringLiteral("灰度分支与流量规则")));
    auto *grayForm = new QFormLayout();
    grayForm->setSpacing(8);
    grayBranchInput_ = makeField(QStringLiteral("gray"), grayCard, QStringLiteral("gray"), QStringLiteral("apolloGrayBranchInput"));
    grayClientAppInput_ = makeField(QStringLiteral("order-service"), grayCard, {}, QStringLiteral("apolloGrayClientAppInput"));
    grayIpsInput_ = makeField(QStringLiteral("10.0.0.1,10.0.0.2"), grayCard, {}, QStringLiteral("apolloGrayIpsInput"));
    grayLabelsInput_ = makeField(QStringLiteral("canary,beta"), grayCard, {}, QStringLiteral("apolloGrayLabelsInput"));
    grayForm->addRow(trText(QStringLiteral("灰度分支名")), grayBranchInput_);
    grayForm->addRow(trText(QStringLiteral("目标 Client AppId")), grayClientAppInput_);
    grayForm->addRow(trText(QStringLiteral("灰度 IP 列表")), grayIpsInput_);
    grayForm->addRow(trText(QStringLiteral("灰度 Label 列表")), grayLabelsInput_);
    gLayout->addLayout(grayForm);

    auto *grayTip = new QLabel(trText(QStringLiteral("安全提示：生成的灰度与发布 curl 脚本始终通过环境变量 APOLLO_OPENAPI_TOKEN 注入鉴权，不会写入明文 Token。")), grayCard);
    grayTip->setProperty("muted", true);
    grayTip->setWordWrap(true);
    gLayout->addWidget(grayTip);

    auto *grayBtns = new QHBoxLayout();
    grayBtns->addStretch(1);
    auto *prevGrayBtn = makeBtn(trText(QStringLiteral("预览灰度 curl")), grayCard, QStringLiteral("apolloPreviewGrayCurlBtn"), true);
    connect(prevGrayBtn, &PushButton::clicked, this, [this] { previewGrayBranchScript(); });
    grayBtns->addWidget(prevGrayBtn);
    gLayout->addLayout(grayBtns);
    pageLayout->addWidget(grayCard);

    auto *rbCard = makeCard(container);
    auto *rLayout = makeCardLayout(rbCard, trText(QStringLiteral("版本回滚")));
    auto *rbForm = new QFormLayout();
    rollbackIdInput_ = makeField(QStringLiteral("1001"), rbCard, {}, QStringLiteral("apolloRollbackIdInput"));
    rbForm->addRow(trText(QStringLiteral("目标 Release ID")), rollbackIdInput_);
    rLayout->addLayout(rbForm);

    auto *rbBtns = new QHBoxLayout();
    rbBtns->addStretch(1);
    auto *prevRbCmd = makeBtn(trText(QStringLiteral("预览回滚命令")), rbCard, QStringLiteral("apolloPreviewRbCmdBtn"));
    auto *prevRbCurl = makeBtn(trText(QStringLiteral("预览回滚 curl")), rbCard, QStringLiteral("apolloPreviewRbCurlBtn"));
    rollbackExecBtn_ = makeBtn(trText(QStringLiteral("执行回滚")), rbCard, QStringLiteral("apolloExecRbBtn"), true);
    rollbackExecBtn_->setEnabled(!profile_.readOnly);
    connect(prevRbCmd, &PushButton::clicked, this, [this] { previewRollbackCommand(); });
    connect(prevRbCurl, &PushButton::clicked, this, [this] { previewRollbackScript(); });
    connect(rollbackExecBtn_, &PushButton::clicked, this, [this] { onExecuteRollback(); });
    rbBtns->addWidget(prevRbCmd);
    rbBtns->addWidget(prevRbCurl);
    rbBtns->addWidget(rollbackExecBtn_);
    rLayout->addLayout(rbBtns);
    pageLayout->addWidget(rbCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ApolloToolsDialog::buildInstancesOpsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(2, 2, 6, 2);
    pageLayout->setSpacing(10);

    auto *instCard = makeCard(container);
    auto *iLayout = makeCardLayout(instCard, trText(QStringLiteral("客户端实例版本一致性分析")));
    auto *topRow = new QHBoxLayout();
    latestReleaseKeyInput_ = makeField(QStringLiteral("20261224120000-abcdef"), instCard, {}, QStringLiteral("apolloLatestKeyInput"));
    loadInstancesBtn_ = makeBtn(trText(QStringLiteral("拉取在线实例")), instCard, QStringLiteral("apolloLoadInstancesBtn"));
    auto *analyzeBtn = makeBtn(trText(QStringLiteral("分析版本一致性")), instCard, QStringLiteral("apolloAnalyzeInstBtn"), true);
    auto *inspectCurlBtn = makeBtn(trText(QStringLiteral("预览巡检 curl")), instCard, QStringLiteral("apolloInspectCurlBtn"));
    connect(loadInstancesBtn_, &PushButton::clicked, this, [this] { onLoadInstances(); });
    connect(analyzeBtn, &PushButton::clicked, this, [this] { previewInstancesAnalysis(); });
    connect(inspectCurlBtn, &PushButton::clicked, this, [this] { previewInspectScript(); });
    topRow->addWidget(new QLabel(trText(QStringLiteral("目标 Release Key")), instCard));
    topRow->addWidget(latestReleaseKeyInput_, 1);
    topRow->addWidget(loadInstancesBtn_);
    topRow->addWidget(analyzeBtn);
    topRow->addWidget(inspectCurlBtn);
    iLayout->addLayout(topRow);

    instancesJsonInput_ = makeCodeArea(
        QStringLiteral("[{\"ip\":\"10.0.0.1\",\"clusterName\":\"default\",\"releaseKey\":\"rk-1\"}]"),
        instCard, 100, QStringLiteral("apolloInstancesJsonInput"));
    iLayout->addWidget(instancesJsonInput_);

    auto *healthRow = new QHBoxLayout();
    instanceHealthBadge_ = makeBadgeLabel(trText(QStringLiteral("待分析")), QStringLiteral("default"), instCard);
    instanceHealthBadge_->setObjectName(QStringLiteral("apolloInstanceHealthBadge"));
    instanceSummaryLabel_ = new QLabel(trText(QStringLiteral("请拉取在线实例或粘贴实例 JSON 后执行分析")), instCard);
    instanceSummaryLabel_->setProperty("muted", true);
    healthRow->addWidget(instanceHealthBadge_);
    healthRow->addWidget(instanceSummaryLabel_, 1);
    iLayout->addLayout(healthRow);

    versionDistTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("Release Key")), trText(QStringLiteral("实例数")),
                    trText(QStringLiteral("占比")), trText(QStringLiteral("状态"))},
        QVector<int>{320, 90, 90, 120}, QStringLiteral("apolloVersionDistTable"), instCard);
    versionDistTable_->setMinimumHeight(110);
    iLayout->addWidget(versionDistTable_);

    outdatedInstTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("滞后实例 IP")), trText(QStringLiteral("数据中心")),
                    trText(QStringLiteral("集群")), trText(QStringLiteral("当前 Release Key"))},
        QVector<int>{160, 120, 120, 260}, QStringLiteral("apolloOutdatedInstTable"), instCard);
    outdatedInstTable_->setMinimumHeight(110);
    iLayout->addWidget(outdatedInstTable_);
    pageLayout->addWidget(instCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ApolloToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与命令预览")), card);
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
    consoleOutput_->setObjectName(QStringLiteral("apolloToolsConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *ApolloToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("apolloToolsStatusLabel"));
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

void ApolloToolsDialog::refreshThemeStyles() {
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

void ApolloToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int ApolloToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString ApolloToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void ApolloToolsDialog::setScopeInputs(const QString &appId,
                                       const QString &env,
                                       const QString &cluster,
                                       const QString &namespaceName,
                                       const QString &operatorName) {
    if (appIdInput_)
        appIdInput_->setText(appId);
    if (envSelect_) {
        const int idx = envSelect_->findData(env.trimmed().toUpper());
        if (idx >= 0)
            envSelect_->setCurrentIndex(idx);
    }
    if (clusterInput_)
        clusterInput_->setText(cluster);
    if (namespaceInput_)
        namespaceInput_->setText(namespaceName);
    if (operatorInput_ && !operatorName.isEmpty())
        operatorInput_->setText(operatorName);
}

void ApolloToolsDialog::setDiffInputs(const QString &draftJson, const QString &publishedJson) {
    if (draftJsonInput_)
        draftJsonInput_->setPlainText(draftJson);
    if (publishedJsonInput_)
        publishedJsonInput_->setPlainText(publishedJson);
}

void ApolloToolsDialog::setSyncInputs(const QString &sourceJson,
                                      const QString &targetJson,
                                      const QString &targetEnv,
                                      bool includeDeletes) {
    if (syncSourceInput_)
        syncSourceInput_->setPlainText(sourceJson);
    if (syncTargetInput_)
        syncTargetInput_->setPlainText(targetJson);
    if (targetEnvSelect_) {
        const int idx = targetEnvSelect_->findData(targetEnv.trimmed().toUpper());
        if (idx >= 0)
            targetEnvSelect_->setCurrentIndex(idx);
    }
    if (syncDeleteCheck_)
        syncDeleteCheck_->setChecked(includeDeletes);
}

void ApolloToolsDialog::setFormatInputs(const QString &content,
                                        ApolloConfigFormat from,
                                        ApolloConfigFormat to) {
    if (formatInput_)
        formatInput_->setPlainText(content);
    if (formatFromSelect_) {
        const int idx = formatFromSelect_->findData(apolloFormatKey(from));
        if (idx >= 0)
            formatFromSelect_->setCurrentIndex(idx);
    }
    if (formatToSelect_) {
        const int idx = formatToSelect_->findData(apolloFormatKey(to));
        if (idx >= 0)
            formatToSelect_->setCurrentIndex(idx);
    }
}

void ApolloToolsDialog::setReleaseInputs(const QString &title,
                                         const QString &comment,
                                         bool emergency,
                                         const QString &releaseId,
                                         const QString &grayAppId,
                                         const QString &grayIps,
                                         const QString &grayLabels) {
    if (releaseTitleInput_)
        releaseTitleInput_->setText(title);
    if (releaseCommentInput_)
        releaseCommentInput_->setText(comment);
    if (emergencyPublishCheck_)
        emergencyPublishCheck_->setChecked(emergency);
    if (rollbackIdInput_ && !releaseId.isEmpty())
        rollbackIdInput_->setText(releaseId);
    if (grayClientAppInput_ && !grayAppId.isEmpty())
        grayClientAppInput_->setText(grayAppId);
    if (grayIpsInput_ && !grayIps.isEmpty())
        grayIpsInput_->setText(grayIps);
    if (grayLabelsInput_ && !grayLabels.isEmpty())
        grayLabelsInput_->setText(grayLabels);
}

void ApolloToolsDialog::setInstancesJson(const QString &instancesJson, const QString &latestReleaseKey) {
    if (instancesJsonInput_)
        instancesJsonInput_->setPlainText(instancesJson);
    if (latestReleaseKeyInput_)
        latestReleaseKeyInput_->setText(latestReleaseKey);
}

ApolloScope ApolloToolsDialog::currentScope() const {
    ApolloScope s;
    s.appId = appIdInput_ ? appIdInput_->text().trimmed() : QString{};
    s.env = envSelect_ ? envSelect_->currentData().toString() : QStringLiteral("DEV");
    s.cluster = clusterInput_ && !clusterInput_->text().trimmed().isEmpty()
        ? clusterInput_->text().trimmed() : QStringLiteral("default");
    s.namespaceName = namespaceInput_ && !namespaceInput_->text().trimmed().isEmpty()
        ? namespaceInput_->text().trimmed() : QStringLiteral("application");
    s.operatorName = operatorInput_ && !operatorInput_->text().trimmed().isEmpty()
        ? operatorInput_->text().trimmed() : QStringLiteral("apollo");
    return s;
}

ApolloScope ApolloToolsDialog::currentTargetScope() const {
    ApolloScope s = currentScope();
    if (targetEnvSelect_)
        s.env = targetEnvSelect_->currentData().toString();
    if (targetClusterInput_ && !targetClusterInput_->text().trimmed().isEmpty())
        s.cluster = targetClusterInput_->text().trimmed();
    if (targetNamespaceInput_ && !targetNamespaceInput_->text().trimmed().isEmpty())
        s.namespaceName = targetNamespaceInput_->text().trimmed();
    return s;
}

QVector<ApolloGrayRule> ApolloToolsDialog::currentGrayRules() const {
    ApolloGrayRule rule;
    rule.clientAppId = grayClientAppInput_ ? grayClientAppInput_->text().trimmed() : QString{};
    if (rule.clientAppId.isEmpty())
        rule.clientAppId = currentScope().appId;
    if (grayIpsInput_)
        rule.clientIpList = grayIpsInput_->text().split(QLatin1Char(','));
    if (grayLabelsInput_)
        rule.clientLabelList = grayLabelsInput_->text().split(QLatin1Char(','));
    return QVector<ApolloGrayRule>{rule};
}

ApolloConfigFormat ApolloToolsDialog::selectedFormat(Select *combo) const {
    if (!combo)
        return ApolloConfigFormat::Properties;
    return parseApolloConfigFormat(combo->currentData().toString());
}

void ApolloToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    consoleOutput_->appendPlainText(text);
    consoleOutput_->appendPlainText(QString());
}

void ApolloToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        footerStatus_->setProperty("tone", tone);
        if (auto *st = footerStatus_->style()) {
            st->unpolish(footerStatus_);
            st->polish(footerStatus_);
        }
    }
}

void ApolloToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    updateBadge(statusBadge_, text, kind);
}

void ApolloToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const btns[] = {
        refreshStatusBtn_, loadItemsBtn_, loadLatestRelBtn_, loadAllRelBtn_,
        publishExecBtn_, rollbackExecBtn_, loadInstancesBtn_
    };
    for (PushButton *btn : btns) {
        if (!btn)
            continue;
        if ((btn == publishExecBtn_ || btn == rollbackExecBtn_) && profile_.readOnly)
            btn->setEnabled(false);
        else
            btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void ApolloToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void ApolloToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<ApolloToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<ApolloToolsDialog> self(this);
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

void ApolloToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void ApolloToolsDialog::runApolloCommand(const QString &taskLabel,
                                         const QString &title,
                                         const QJsonObject &command,
                                         std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, jsonPretty(command)));
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, command, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<ApolloToolsDialog> self) mutable {
        const QueryResult res = apolloExecuteCommand(prof, command, cancel);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (self.isNull())
                return;
            if (res.cancelled) {
                const QString msg = trText(QStringLiteral("操作已取消"));
                self->appendConsole(msg);
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(msg);
            } else if (!res.error.isEmpty()) {
                self->finishWorkerWithError(res.error);
                return;
            } else if (onSuccess) {
                onSuccess(res);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void ApolloToolsDialog::populateDiffTable(QTableWidget *table, const ApolloDiffSummary &summary) {
    if (!table)
        return;
    table->setRowCount(int(summary.entries.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignCenter,
        Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter
    };
    for (int r = 0; r < int(summary.entries.size()); ++r) {
        const ApolloDiffEntry &e = summary.entries.at(r);
        setRowValues(table, r, QStringList{diffKindLabel(e.kind), e.key, e.oldValue, e.newValue, e.comment}, aligns);
    }
}

void ApolloToolsDialog::populateInstancesAnalysis(const ApolloInstanceAnalysis &analysis) {
    updateBadge(instanceHealthBadge_, analysis.healthLabel, analysis.healthTone);
    const QString summary = trText(QStringLiteral("总实例：%1  ·  最新一致：%2  ·  滞后：%3  ·  未知：%4  ·  一致率：%5%"))
                                .arg(analysis.totalInstances)
                                .arg(analysis.upToDateCount)
                                .arg(analysis.outdatedCount)
                                .arg(analysis.unknownCount)
                                .arg(QString::number(analysis.consistencyPercent, 'f', 1));
    if (instanceSummaryLabel_)
        instanceSummaryLabel_->setText(summary);

    if (versionDistTable_) {
        versionDistTable_->setRowCount(int(analysis.distribution.size()));
        const QVector<Qt::Alignment> aligns{Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
                                            Qt::AlignRight | Qt::AlignVCenter, Qt::AlignCenter};
        for (int r = 0; r < int(analysis.distribution.size()); ++r) {
            const ApolloVersionBucket &b = analysis.distribution.at(r);
            setRowValues(versionDistTable_, r, QStringList{b.releaseKey, QString::number(b.count),
                QStringLiteral("%1%").arg(QString::number(b.sharePercent, 'f', 1)),
                b.isLatest ? trText(QStringLiteral("最新")) : trText(QStringLiteral("滞后"))}, aligns);
        }
    }
    if (outdatedInstTable_) {
        outdatedInstTable_->setRowCount(int(analysis.outdatedInstances.size()));
        for (int r = 0; r < int(analysis.outdatedInstances.size()); ++r) {
            const ApolloInstanceInfo &inst = analysis.outdatedInstances.at(r);
            setRowValues(outdatedInstTable_, r, QStringList{inst.ip, inst.dataCenter, inst.cluster, inst.releaseKey});
        }
    }
    appendConsole(summary);
    setStatusMessage(summary);
}

void ApolloToolsDialog::previewNamespaceItemsCommand() {
    try {
        const ApolloScope s = currentScope();
        const QJsonObject cmd = apolloMutationCommand(QStringLiteral("items"), s.appId, s.env, s.cluster, s.namespaceName);
        const ApolloRequest req = apolloCommand(cmd);
        appendConsole(QStringLiteral("// %1 %2\n%3")
                          .arg(QString::fromLatin1(req.method), QString::fromUtf8(req.path), jsonPretty(cmd)));
        setStatusMessage(trText(QStringLiteral("已预览命名空间配置查询命令")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewDraftDiff() {
    QString err1;
    QString err2;
    const QVector<ApolloConfigItem> draft = parseApolloItemsJson(draftJsonInput_->toPlainText(), &err1);
    const QMap<QString, QString> published = parseApolloReleaseConfigsJson(publishedJsonInput_->toPlainText(), nullptr, nullptr, &err2);
    if (!err1.isEmpty() || !err2.isEmpty()) {
        const QString msg = err1.isEmpty() ? err2 : err1;
        setStatusMessage(msg, QStringLiteral("danger"));
        appendConsole(msg);
        return;
    }
    const ApolloDiffSummary summary = diffApolloDraftVsPublished(draft, published);
    populateDiffTable(diffTable_, summary);
    const QString text = trText(QStringLiteral("新增：%1  ·  修改：%2  ·  删除：%3  ·  未变更：%4"))
                             .arg(summary.added).arg(summary.modified).arg(summary.deleted).arg(summary.unchanged);
    if (diffSummaryLabel_)
        diffSummaryLabel_->setText(text);
    appendConsole(summary.unifiedDiff.isEmpty() ? trText(QStringLiteral("草稿与已发布版本完全一致。")) : summary.unifiedDiff);
    setStatusMessage(text);
}

void ApolloToolsDialog::previewSyncCommands() {
    try {
        QString err1;
        QString err2;
        const QVector<ApolloConfigItem> src = parseApolloItemsJson(syncSourceInput_->toPlainText(), &err1);
        const QVector<ApolloConfigItem> dst = parseApolloItemsJson(syncTargetInput_->toPlainText(), &err2);
        if (!err1.isEmpty() || !err2.isEmpty()) {
            setStatusMessage(err1.isEmpty() ? err2 : err1, QStringLiteral("danger"));
            return;
        }
        const ApolloDiffSummary diff = diffApolloEnvironments(src, dst);
        populateDiffTable(syncDiffTable_, diff);
        const bool includeDel = syncDeleteCheck_ && syncDeleteCheck_->isChecked();
        const QVector<QJsonObject> cmds = buildApolloSyncCommands(currentTargetScope(), src, dst, includeDel);
        QJsonArray arr;
        for (int i = 0; i < int(cmds.size()); ++i)
            arr.append(cmds.at(i));
        const QString text = trText(QStringLiteral("待执行命令：%1（新增 %2，修改 %3，删除 %4）"))
                                 .arg(int(cmds.size())).arg(diff.added).arg(diff.modified).arg(includeDel ? diff.deleted : 0);
        if (syncSummaryLabel_)
            syncSummaryLabel_->setText(text);
        appendConsole(QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented)));
        setStatusMessage(text);
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewSyncScript() {
    try {
        QString err1;
        QString err2;
        const QVector<ApolloConfigItem> src = parseApolloItemsJson(syncSourceInput_->toPlainText(), &err1);
        const QVector<ApolloConfigItem> dst = parseApolloItemsJson(syncTargetInput_->toPlainText(), &err2);
        if (!err1.isEmpty() || !err2.isEmpty()) {
            setStatusMessage(err1.isEmpty() ? err2 : err1, QStringLiteral("danger"));
            return;
        }
        const bool includeDel = syncDeleteCheck_ && syncDeleteCheck_->isChecked();
        const QString script = buildApolloSyncCurlScript(profile_, currentTargetScope(), src, dst, includeDel);
        appendConsole(script);
        setStatusMessage(trText(QStringLiteral("已生成跨环境同步 curl 脚本（使用 APOLLO_OPENAPI_TOKEN 环境变量）")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewFormatValidation() {
    const ApolloConfigFormat fmt = selectedFormat(formatFromSelect_);
    const ApolloFormatResult res = validateApolloConfig(formatInput_->toPlainText(), fmt);
    if (res.ok) {
        const QString msg = trText(QStringLiteral("语法校验通过（格式：%1，键数：%2，警告：%3）"))
                                .arg(apolloFormatKey(fmt)).arg(res.keyCount).arg(int(res.warnings.size()));
        if (formatStatusLabel_)
            formatStatusLabel_->setText(msg);
        if (formatOutput_)
            formatOutput_->setPlainText(res.warnings.isEmpty() ? res.converted : res.warnings.join(QLatin1Char('\n')));
        appendConsole(msg);
        setStatusMessage(msg);
    } else {
        const QString msg = res.errors.join(QLatin1Char('\n'));
        if (formatStatusLabel_)
            formatStatusLabel_->setText(trText(QStringLiteral("语法校验失败（错误数：%1）")).arg(int(res.errors.size())));
        if (formatOutput_)
            formatOutput_->setPlainText(msg);
        appendConsole(msg);
        setStatusMessage(trText(QStringLiteral("配置语法校验未通过")), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewFormatConversion() {
    const ApolloConfigFormat from = selectedFormat(formatFromSelect_);
    const ApolloConfigFormat to = selectedFormat(formatToSelect_);
    const ApolloFormatResult res = convertApolloConfig(formatInput_->toPlainText(), from, to);
    if (res.ok) {
        if (formatOutput_)
            formatOutput_->setPlainText(res.converted);
        const QString msg = trText(QStringLiteral("已转换 %1 -> %2（键数：%3）"))
                                .arg(apolloFormatKey(from), apolloFormatKey(to)).arg(res.keyCount);
        if (formatStatusLabel_)
            formatStatusLabel_->setText(msg);
        appendConsole(res.converted);
        setStatusMessage(msg);
    } else {
        const QString msg = res.errors.join(QLatin1Char('\n'));
        if (formatOutput_)
            formatOutput_->setPlainText(msg);
        if (formatStatusLabel_)
            formatStatusLabel_->setText(trText(QStringLiteral("格式转换失败")));
        appendConsole(msg);
        setStatusMessage(trText(QStringLiteral("格式转换失败")), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewPublishCommand() {
    try {
        const QJsonObject cmd = buildApolloPublishCommand(
            currentScope(),
            releaseTitleInput_->text(),
            releaseCommentInput_->text(),
            emergencyPublishCheck_->isChecked());
        appendConsole(jsonPretty(cmd));
        setStatusMessage(trText(QStringLiteral("已预览发布命令")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewPublishScript() {
    try {
        const QString script = buildApolloPublishCurlScript(
            profile_,
            currentScope(),
            releaseTitleInput_->text(),
            releaseCommentInput_->text(),
            emergencyPublishCheck_->isChecked());
        appendConsole(script);
        setStatusMessage(trText(QStringLiteral("已预览发布 curl 脚本")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewRollbackCommand() {
    try {
        const QJsonObject cmd = buildApolloRollbackCommand(currentScope(), rollbackIdInput_->text());
        appendConsole(jsonPretty(cmd));
        setStatusMessage(trText(QStringLiteral("已预览回滚命令")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewRollbackScript() {
    try {
        const QString script = buildApolloRollbackCurlScript(profile_, currentScope(), rollbackIdInput_->text());
        appendConsole(script);
        setStatusMessage(trText(QStringLiteral("已预览回滚 curl 脚本")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewGrayBranchScript() {
    try {
        const QString branch = grayBranchInput_ ? grayBranchInput_->text().trimmed() : QStringLiteral("gray");
        const QString script = buildApolloGrayBranchCurlScript(profile_, currentScope(), currentGrayRules(), branch);
        appendConsole(script);
        setStatusMessage(trText(QStringLiteral("已预览灰度分支与规则 curl 脚本")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::previewInstancesAnalysis() {
    QString err;
    const QVector<ApolloInstanceInfo> instances = parseApolloInstancesJson(instancesJsonInput_->toPlainText(), &err);
    if (!err.isEmpty()) {
        setStatusMessage(err, QStringLiteral("danger"));
        appendConsole(err);
        return;
    }
    const ApolloInstanceAnalysis analysis = analyzeApolloInstances(instances, latestReleaseKeyInput_->text());
    populateInstancesAnalysis(analysis);
}

void ApolloToolsDialog::previewInspectScript() {
    try {
        const QString script = buildApolloInspectCurlScript(profile_, currentScope());
        appendConsole(script);
        setStatusMessage(trText(QStringLiteral("已预览巡检 curl 脚本")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::onRefreshStatus() {
    runApolloCommand(trText(QStringLiteral("正在探测 Apollo OpenAPI 连接")),
                     QStringLiteral("info"),
                     QJsonObject{{QStringLiteral("operation"), QStringLiteral("info")}},
                     [this](const QueryResult &res) {
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        const QString appCount = res.rows.isEmpty() ? QStringLiteral("0") : res.rows.at(0).value(2).toString();
        setStatusMessage(trText(QStringLiteral("Apollo OpenAPI 在线（可访问应用数：%1）")).arg(appCount));
    });
}

void ApolloToolsDialog::onLoadNamespaceItems() {
    try {
        const ApolloScope s = currentScope();
        const QJsonObject cmd = apolloMutationCommand(QStringLiteral("items"), s.appId, s.env, s.cluster, s.namespaceName);
        runApolloCommand(trText(QStringLiteral("正在读取命名空间配置项")), QStringLiteral("items"), cmd,
                         [this](const QueryResult &res) {
            if (draftJsonInput_)
                draftJsonInput_->setPlainText(queryRowsToItemsJson(res));
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条草稿配置项")).arg(int(res.rows.size())));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::onLoadLatestRelease() {
    try {
        const ApolloScope s = currentScope();
        const QJsonObject cmd = apolloMutationCommand(QStringLiteral("releases"), s.appId, s.env, s.cluster, s.namespaceName,
                                                      QJsonObject{{QStringLiteral("latest"), true}});
        runApolloCommand(trText(QStringLiteral("正在读取最新发布版本")), QStringLiteral("releases/latest"), cmd,
                         [this](const QueryResult &res) {
            if (!res.rows.isEmpty()) {
                const auto &row = res.rows.at(0);
                QJsonObject rel;
                rel.insert(QStringLiteral("id"), row.value(0).toString());
                rel.insert(QStringLiteral("name"), row.value(1).toString());
                rel.insert(QStringLiteral("releaseKey"), row.value(2).toString());
                rel.insert(QStringLiteral("configurations"), row.value(5).toString());
                if (publishedJsonInput_)
                    publishedJsonInput_->setPlainText(jsonPretty(rel));
                if (latestReleaseKeyInput_)
                    latestReleaseKeyInput_->setText(row.value(2).toString());
            }
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载最新发布版本")));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::onLoadAllReleases() {
    try {
        const ApolloScope s = currentScope();
        const QJsonObject cmd = apolloMutationCommand(QStringLiteral("releases"), s.appId, s.env, s.cluster, s.namespaceName,
                                                      QJsonObject{{QStringLiteral("page"), 0}, {QStringLiteral("size"), 20}});
        runApolloCommand(trText(QStringLiteral("正在读取发布历史")), QStringLiteral("releases/all"), cmd,
                         [this](const QueryResult &res) {
            QJsonArray arr;
            for (int i = 0; i < int(res.rows.size()); ++i) {
                const auto &row = res.rows.at(i);
                arr.append(QJsonObject{
                    {QStringLiteral("id"), row.value(0).toString()},
                    {QStringLiteral("name"), row.value(1).toString()},
                    {QStringLiteral("releaseKey"), row.value(2).toString()},
                    {QStringLiteral("releasedBy"), row.value(3).toString()},
                    {QStringLiteral("releasedAt"), row.value(4).toString()}
                });
            }
            appendConsole(QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented)));
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条发布历史")).arg(int(res.rows.size())));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::onExecutePublish() {
    try {
        const QJsonObject cmd = buildApolloPublishCommand(
            currentScope(),
            releaseTitleInput_->text(),
            releaseCommentInput_->text(),
            emergencyPublishCheck_->isChecked());
        runApolloCommand(trText(QStringLiteral("正在发布 Apollo 命名空间")), QStringLiteral("publish"), cmd,
                         [this](const QueryResult &res) {
            setHeaderBadge(trText(QStringLiteral("已发布")), QStringLiteral("success"));
            const QString key = res.rows.isEmpty() ? QString{} : res.rows.at(0).value(2).toString();
            setStatusMessage(key.isEmpty()
                                 ? trText(QStringLiteral("命名空间发布成功"))
                                 : trText(QStringLiteral("命名空间发布成功（Release Key：%1）")).arg(key));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::onExecuteRollback() {
    try {
        const QJsonObject cmd = buildApolloRollbackCommand(currentScope(), rollbackIdInput_->text());
        runApolloCommand(trText(QStringLiteral("正在回滚 Apollo 发布")), QStringLiteral("rollback"), cmd,
                         [this](const QueryResult &) {
            setHeaderBadge(trText(QStringLiteral("已回滚")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("发布回滚成功")));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ApolloToolsDialog::onLoadInstances() {
    try {
        const ApolloScope s = currentScope();
        const QJsonObject cmd = apolloMutationCommand(QStringLiteral("instances"), s.appId, s.env, s.cluster, s.namespaceName);
        runApolloCommand(trText(QStringLiteral("正在查询在线客户端实例")), QStringLiteral("instances"), cmd,
                         [this](const QueryResult &res) {
            const QString json = queryRowsToInstancesJson(res);
            if (instancesJsonInput_)
                instancesJsonInput_->setPlainText(json);
            const auto instances = parseApolloInstancesJson(json);
            populateInstancesAnalysis(analyzeApolloInstances(instances, latestReleaseKeyInput_->text()));
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

} // namespace quesail::ui
