// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "consul_tools_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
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

void setRowValues(QTableWidget *table,
                  int row,
                  const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        auto *item = new QTableWidgetItem(values.at(c));
        item->setTextAlignment(c < int(aligns.size()) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter));
        table->setItem(row, c, item);
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const int port = (profile.port > 0 && profile.port <= 65535) ? profile.port : 8500;
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString scheme = profile.tls ? QStringLiteral("HTTPS") : QStringLiteral("HTTP");
    const QString mode = profile.readOnly ? trText(QStringLiteral("只读")) : trText(QStringLiteral("读写"));
    return QStringLiteral("%1  ·  %2://%3:%4  ·  %5").arg(name, scheme, host).arg(port).arg(mode);
}

QString diffKindLabel(ConsulKvDiffKind kind) {
    switch (kind) {
    case ConsulKvDiffKind::Added:
        return trText(QStringLiteral("新增"));
    case ConsulKvDiffKind::Removed:
        return trText(QStringLiteral("删除"));
    case ConsulKvDiffKind::Modified:
        return trText(QStringLiteral("修改"));
    case ConsulKvDiffKind::Unchanged:
        return trText(QStringLiteral("未变"));
    }
    return trText(QStringLiteral("未变"));
}

QString formatErrorSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（返回行数：%1，耗时：%2 ms）"))
        .arg(int(res.rows.size()))
        .arg(res.elapsedMs);
}

quint64 parseUiUint64(TextInput *input, const QString &label) {
    if (!input)
        return 0;
    const QString text = input->text().trimmed();
    if (text.isEmpty())
        return 0;
    bool ok = false;
    const quint64 val = text.toULongLong(&ok);
    if (!ok)
        throw std::runtime_error(trText(QStringLiteral("%1 必须为无符号整数")).arg(label).toUtf8().constData());
    return val;
}

} // namespace

ConsulToolsDialog::ConsulToolsDialog(const ConnectionProfile &profile,
                                     QWidget *parent,
                                     int initialTab,
                                     const QString &initialPrefix)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("consulToolsDialog"));
    setWindowTitle(trText(QStringLiteral("Consul 工具与运维中心")));
    resize(1040, 720);
    setMinimumSize(860, 580);
    buildUi(initialPrefix);
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    if (initialTab >= 0 && pages_ && initialTab < pages_->count())
        switchToPage(initialTab);
    setStatusMessage(trText(QStringLiteral("就绪")));
}

ConsulToolsDialog::~ConsulToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void ConsulToolsDialog::buildUi(const QString &initialPrefix) {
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
    sidebar_->setObjectName(QStringLiteral("consulToolsSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("KV 快照与 Diff")),
        trText(QStringLiteral("服务与健康检查")),
        trText(QStringLiteral("Session 与分布式锁")),
        trText(QStringLiteral("ACL、集群与快照"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("consulToolsPages"));
    pages_->addWidget(buildKvSnapshotPage(initialPrefix));
    pages_->addWidget(buildHealthPage());
    pages_->addWidget(buildSessionLockPage());
    pages_->addWidget(buildAclClusterPage());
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

QFrame *ConsulToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *ConsulToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *ConsulToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *ConsulToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("Consul 工具与运维中心")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(QStringLiteral("Consul"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("consulToolsEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("consulToolsStatusBadge"));
    refreshStatusBtn_ = makeBtn(trText(QStringLiteral("检测令牌")), card, QStringLiteral("consulRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onLoadAclSelf(); });

    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *ConsulToolsDialog::buildKvSnapshotPage(const QString &initialPrefix) {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(2, 2, 6, 2);
    pageLayout->setSpacing(10);

    // Card 1: KV Prefix Scanner & Snapshot Export
    auto *scanCard = makeCard(container);
    auto *sLayout = makeCardLayout(scanCard, trText(QStringLiteral("KV 前缀扫描与快照导出")));

    auto *scopeRow = new QHBoxLayout();
    const QString effectivePrefix = initialPrefix.isEmpty() ? profile_.database : initialPrefix;
    kvPrefixInput_ = makeField(trText(QStringLiteral("前缀，例如 config/app/")), scanCard,
                               effectivePrefix, QStringLiteral("consulKvPrefixInput"));
    kvDcInput_ = makeField(trText(QStringLiteral("dc（可选）")), scanCard, {}, QStringLiteral("consulKvDcInput"));
    kvNsInput_ = makeField(trText(QStringLiteral("ns（可选）")), scanCard);
    kvPartitionInput_ = makeField(trText(QStringLiteral("partition（可选）")), scanCard);
    scopeRow->addWidget(new QLabel(trText(QStringLiteral("前缀")), scanCard));
    scopeRow->addWidget(kvPrefixInput_, 2);
    scopeRow->addWidget(kvDcInput_, 1);
    scopeRow->addWidget(kvNsInput_, 1);
    scopeRow->addWidget(kvPartitionInput_, 1);
    sLayout->addLayout(scopeRow);

    auto *scanBtnRow = new QHBoxLayout();
    kvScanKeysBtn_ = makeBtn(trText(QStringLiteral("扫描键列表")), scanCard, QStringLiteral("consulKvScanKeysBtn"));
    kvLoadListBtn_ = makeBtn(trText(QStringLiteral("递归加载 KV")), scanCard, QStringLiteral("consulKvLoadListBtn"), true);
    auto *prevKeysBtn = makeBtn(trText(QStringLiteral("预览 keys 命令")), scanCard, QStringLiteral("consulPreviewKvKeysBtn"));
    auto *exportJsonBtn = makeBtn(trText(QStringLiteral("导出 JSON 快照")), scanCard, QStringLiteral("consulExportJsonBtn"));
    auto *exportYamlBtn = makeBtn(trText(QStringLiteral("导出 YAML 快照")), scanCard, QStringLiteral("consulExportYamlBtn"));
    auto *asBaseBtn = makeBtn(trText(QStringLiteral("设为 Diff 基线")), scanCard);
    auto *asTargetBtn = makeBtn(trText(QStringLiteral("设为 Diff 目标")), scanCard);
    connect(kvScanKeysBtn_, &PushButton::clicked, this, [this] { onScanKvKeys(); });
    connect(kvLoadListBtn_, &PushButton::clicked, this, [this] { onLoadKvSnapshot(); });
    connect(prevKeysBtn, &PushButton::clicked, this, [this] { previewKvKeysCommand(); });
    connect(exportJsonBtn, &PushButton::clicked, this, [this] { previewSnapshotJsonExport(); });
    connect(exportYamlBtn, &PushButton::clicked, this, [this] { previewSnapshotYamlExport(); });
    connect(asBaseBtn, &PushButton::clicked, this, [this] { onLoadBaselineFromTable(); });
    connect(asTargetBtn, &PushButton::clicked, this, [this] { onLoadTargetFromTable(); });
    scanBtnRow->addWidget(kvScanKeysBtn_);
    scanBtnRow->addWidget(kvLoadListBtn_);
    scanBtnRow->addWidget(prevKeysBtn);
    scanBtnRow->addWidget(exportJsonBtn);
    scanBtnRow->addWidget(exportYamlBtn);
    scanBtnRow->addStretch(1);
    scanBtnRow->addWidget(asBaseBtn);
    scanBtnRow->addWidget(asTargetBtn);
    sLayout->addLayout(scanBtnRow);

    kvTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("键")),
            trText(QStringLiteral("值")),
            QStringLiteral("Flags"),
            QStringLiteral("ModifyIndex"),
            QStringLiteral("Session")
        },
        QVector<int>{220, 260, 70, 96, 140},
        QStringLiteral("consulKvTable"),
        scanCard);
    kvTable_->setMinimumHeight(130);
    sLayout->addWidget(kvTable_);
    pageLayout->addWidget(scanCard);

    // Card 2: KV Prefix Diff
    auto *diffCard = makeCard(container);
    auto *dLayout = makeCardLayout(diffCard, trText(QStringLiteral("KV 前缀快照对比（Diff）")));
    auto *editorsRow = new QHBoxLayout();
    auto *baseCol = new QVBoxLayout();
    baseCol->addWidget(new QLabel(trText(QStringLiteral("基线快照 JSON")), diffCard));
    diffBaselineInput_ = new MultiLineInput(diffCard);
    diffBaselineInput_->setObjectName(QStringLiteral("consulDiffBaselineInput"));
    diffBaselineInput_->setProperty("i18nSkip", true);
    diffBaselineInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    diffBaselineInput_->setMinimumHeight(92);
    baseCol->addWidget(diffBaselineInput_);

    auto *targetCol = new QVBoxLayout();
    targetCol->addWidget(new QLabel(trText(QStringLiteral("目标快照 JSON")), diffCard));
    diffTargetInput_ = new MultiLineInput(diffCard);
    diffTargetInput_->setObjectName(QStringLiteral("consulDiffTargetInput"));
    diffTargetInput_->setProperty("i18nSkip", true);
    diffTargetInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    diffTargetInput_->setMinimumHeight(92);
    targetCol->addWidget(diffTargetInput_);

    editorsRow->addLayout(baseCol, 1);
    editorsRow->addLayout(targetCol, 1);
    dLayout->addLayout(editorsRow);

    auto *diffActionRow = new QHBoxLayout();
    diffSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未执行对比")), diffCard);
    diffSummaryLabel_->setObjectName(QStringLiteral("consulDiffSummaryLabel"));
    diffSummaryLabel_->setProperty("muted", true);
    auto *runDiffBtn = makeBtn(trText(QStringLiteral("执行 Diff")), diffCard, QStringLiteral("consulPreviewDiffBtn"), true);
    connect(runDiffBtn, &PushButton::clicked, this, [this] { previewSnapshotDiff(); });
    diffActionRow->addWidget(diffSummaryLabel_, 1);
    diffActionRow->addWidget(runDiffBtn);
    dLayout->addLayout(diffActionRow);

    diffTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("变更")),
            trText(QStringLiteral("键")),
            trText(QStringLiteral("旧值")),
            trText(QStringLiteral("新值")),
            QStringLiteral("Flags")
        },
        QVector<int>{68, 220, 200, 200, 90},
        QStringLiteral("consulDiffTable"),
        diffCard);
    diffTable_->setMinimumHeight(110);
    dLayout->addWidget(diffTable_);
    pageLayout->addWidget(diffCard);

    // Card 3: Atomic KV Transaction (/v1/txn)
    auto *txnCard = makeCard(container);
    auto *tLayout = makeCardLayout(txnCard, trText(QStringLiteral("原子 KV 事务（/v1/txn）")));
    auto *txnRow = new QHBoxLayout();
    txnVerbSelect_ = new Select(txnCard);
    txnVerbSelect_->setObjectName(QStringLiteral("consulTxnVerbSelect"));
    const QStringList verbs = QStringList{
        QStringLiteral("set"), QStringLiteral("cas"), QStringLiteral("delete"),
        QStringLiteral("delete-tree"), QStringLiteral("delete-cas"),
        QStringLiteral("check-index"), QStringLiteral("check-not-exists"),
        QStringLiteral("get"), QStringLiteral("get-tree")
    };
    for (int i = 0; i < int(verbs.size()); ++i)
        txnVerbSelect_->addItem(verbs.at(i), verbs.at(i));
    txnKeyInput_ = makeField(trText(QStringLiteral("键名，例如 app/config/env")), txnCard,
                             QStringLiteral("app/config/env"), QStringLiteral("consulTxnKeyInput"));
    txnValueInput_ = makeField(trText(QStringLiteral("值（set/cas 必填）")), txnCard, {},
                               QStringLiteral("consulTxnValueInput"));
    txnFlagsInput_ = makeField(QStringLiteral("Flags"), txnCard, QStringLiteral("0"));
    txnIndexInput_ = makeField(QStringLiteral("Index"), txnCard, QStringLiteral("0"));
    txnRow->addWidget(txnVerbSelect_);
    txnRow->addWidget(txnKeyInput_, 2);
    txnRow->addWidget(txnValueInput_, 2);
    txnRow->addWidget(txnFlagsInput_, 1);
    txnRow->addWidget(txnIndexInput_, 1);
    tLayout->addLayout(txnRow);

    auto *txnBtnRow = new QHBoxLayout();
    txnBtnRow->addStretch(1);
    auto *prevTxnBtn = makeBtn(trText(QStringLiteral("预览事务 JSON 与 curl")), txnCard, QStringLiteral("consulPreviewTxnBtn"));
    connect(prevTxnBtn, &PushButton::clicked, this, [this] { previewTxnCommand(); });
    txnBtnRow->addWidget(prevTxnBtn);
    tLayout->addLayout(txnBtnRow);
    pageLayout->addWidget(txnCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ConsulToolsDialog::buildHealthPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(2, 2, 6, 2);
    pageLayout->setSpacing(10);

    auto *filterCard = makeCard(container);
    auto *fLayout = makeCardLayout(filterCard, trText(QStringLiteral("服务目录与健康检查查询")));
    auto *row = new QHBoxLayout();
    healthServiceFilter_ = makeField(trText(QStringLiteral("服务名（留空表示全部）")), filterCard,
                                     {}, QStringLiteral("consulHealthServiceFilter"));
    healthStateFilter_ = new Select(filterCard);
    healthStateFilter_->addItem(QStringLiteral("any"), QStringLiteral("any"));
    healthStateFilter_->addItem(QStringLiteral("passing"), QStringLiteral("passing"));
    healthStateFilter_->addItem(QStringLiteral("warning"), QStringLiteral("warning"));
    healthStateFilter_->addItem(QStringLiteral("critical"), QStringLiteral("critical"));
    auto *prevHealthBtn = makeBtn(trText(QStringLiteral("预览健康检查 curl")), filterCard, QStringLiteral("consulPreviewHealthCurlBtn"));
    auto *prevCatalogBtn = makeBtn(trText(QStringLiteral("预览服务目录 curl")), filterCard, QStringLiteral("consulPreviewCatalogCurlBtn"));
    connect(prevHealthBtn, &PushButton::clicked, this, [this] { previewHealthChecksScript(); });
    connect(prevCatalogBtn, &PushButton::clicked, this, [this] { previewCatalogServicesScript(); });
    row->addWidget(new QLabel(trText(QStringLiteral("服务")), filterCard));
    row->addWidget(healthServiceFilter_, 2);
    row->addWidget(new QLabel(trText(QStringLiteral("状态")), filterCard));
    row->addWidget(healthStateFilter_);
    row->addWidget(prevHealthBtn);
    row->addWidget(prevCatalogBtn);
    fLayout->addLayout(row);
    pageLayout->addWidget(filterCard);

    auto *analysisCard = makeCard(container);
    auto *aLayout = makeCardLayout(analysisCard, trText(QStringLiteral("健康检查 JSON 解析与异常定位")));
    healthJsonInput_ = new MultiLineInput(analysisCard);
    healthJsonInput_->setObjectName(QStringLiteral("consulHealthJsonInput"));
    healthJsonInput_->setProperty("i18nSkip", true);
    healthJsonInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    healthJsonInput_->setPlaceholderText(trText(QStringLiteral("粘贴 /v1/health/state/any 或 /v1/health/checks/:service 返回的 JSON 数组")));
    healthJsonInput_->setMinimumHeight(100);
    aLayout->addWidget(healthJsonInput_);

    auto *actRow = new QHBoxLayout();
    healthSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未加载健康检查数据")), analysisCard);
    healthSummaryLabel_->setObjectName(QStringLiteral("consulHealthSummaryLabel"));
    healthSummaryLabel_->setProperty("muted", true);
    auto *analyzeBtn = makeBtn(trText(QStringLiteral("解析并分析")), analysisCard, QStringLiteral("consulAnalyzeHealthBtn"), true);
    connect(analyzeBtn, &PushButton::clicked, this, [this] { onAnalyzeHealthJson(); });
    actRow->addWidget(healthSummaryLabel_, 1);
    actRow->addWidget(analyzeBtn);
    aLayout->addLayout(actRow);

    healthServicesTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("服务")),
            trText(QStringLiteral("总检查")),
            QStringLiteral("Passing"),
            QStringLiteral("Warning"),
            QStringLiteral("Critical"),
            trText(QStringLiteral("节点"))
        },
        QVector<int>{180, 72, 72, 72, 72, 220},
        QStringLiteral("consulHealthServicesTable"),
        analysisCard);
    healthServicesTable_->setMinimumHeight(120);
    aLayout->addWidget(healthServicesTable_);

    healthChecksTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("状态")),
            trText(QStringLiteral("服务")),
            trText(QStringLiteral("节点")),
            QStringLiteral("CheckID"),
            trText(QStringLiteral("输出"))
        },
        QVector<int>{88, 130, 120, 160, 220},
        QStringLiteral("consulHealthChecksTable"),
        analysisCard);
    healthChecksTable_->setMinimumHeight(150);
    aLayout->addWidget(healthChecksTable_);
    pageLayout->addWidget(analysisCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ConsulToolsDialog::buildSessionLockPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(2, 2, 6, 2);
    pageLayout->setSpacing(10);

    auto *inspectCard = makeCard(container);
    auto *iLayout = makeCardLayout(inspectCard, trText(QStringLiteral("Session 列表解析")));
    sessionJsonInput_ = new MultiLineInput(inspectCard);
    sessionJsonInput_->setObjectName(QStringLiteral("consulSessionJsonInput"));
    sessionJsonInput_->setProperty("i18nSkip", true);
    sessionJsonInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sessionJsonInput_->setPlaceholderText(trText(QStringLiteral("粘贴 /v1/session/list 返回的 JSON 数组")));
    sessionJsonInput_->setMinimumHeight(92);
    iLayout->addWidget(sessionJsonInput_);

    auto *iBtnRow = new QHBoxLayout();
    auto *prevListBtn = makeBtn(trText(QStringLiteral("预览列表 curl")), inspectCard, QStringLiteral("consulPreviewSessionListBtn"));
    auto *parseBtn = makeBtn(trText(QStringLiteral("解析 Session")), inspectCard, QStringLiteral("consulParseSessionsBtn"), true);
    connect(prevListBtn, &PushButton::clicked, this, [this] { previewSessionListScript(); });
    connect(parseBtn, &PushButton::clicked, this, [this] { onParseSessionsJson(); });
    iBtnRow->addStretch(1);
    iBtnRow->addWidget(prevListBtn);
    iBtnRow->addWidget(parseBtn);
    iLayout->addLayout(iBtnRow);

    sessionsTable_ = makeStyledTable(
        QStringList{
            QStringLiteral("ID"),
            trText(QStringLiteral("名称")),
            trText(QStringLiteral("节点")),
            QStringLiteral("Behavior"),
            QStringLiteral("TTL"),
            QStringLiteral("LockDelay(s)"),
            trText(QStringLiteral("关联检查"))
        },
        QVector<int>{210, 120, 110, 80, 72, 90, 140},
        QStringLiteral("consulSessionsTable"),
        inspectCard);
    sessionsTable_->setMinimumHeight(130);
    iLayout->addWidget(sessionsTable_);
    pageLayout->addWidget(inspectCard);

    auto *opsCard = makeCard(container);
    auto *oLayout = makeCardLayout(opsCard, trText(QStringLiteral("Session 维护与分布式锁脚本生成")));
    auto *form = new QFormLayout();
    form->setSpacing(8);
    sessionIdInput_ = makeField(QStringLiteral("xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx"), opsCard,
                                {}, QStringLiteral("consulSessionIdInput"));
    sessionNameInput_ = makeField(trText(QStringLiteral("例如 leader-election")), opsCard);
    sessionNodeInput_ = makeField(trText(QStringLiteral("节点名（可选）")), opsCard);
    sessionTtlInput_ = makeField(QStringLiteral("30s"), opsCard, QStringLiteral("30s"));
    sessionBehaviorSelect_ = new Select(opsCard);
    sessionBehaviorSelect_->addItem(QStringLiteral("release"), QStringLiteral("release"));
    sessionBehaviorSelect_->addItem(QStringLiteral("delete"), QStringLiteral("delete"));
    sessionLockDelaySpin_ = new NumberInput(opsCard);
    sessionLockDelaySpin_->setRange(0, 60);
    sessionLockDelaySpin_->setValue(15);
    lockKeyInput_ = makeField(trText(QStringLiteral("例如 locks/service-leader")), opsCard,
                              {}, QStringLiteral("consulLockKeyInput"));
    lockValueInput_ = makeField(trText(QStringLiteral("持有者标识（可选）")), opsCard);

    auto *row1 = new QHBoxLayout();
    row1->addWidget(sessionNameInput_, 2);
    row1->addWidget(sessionNodeInput_, 2);
    row1->addWidget(sessionTtlInput_, 1);
    row1->addWidget(sessionBehaviorSelect_);
    row1->addWidget(sessionLockDelaySpin_);

    form->addRow(QStringLiteral("Session ID"), sessionIdInput_);
    form->addRow(trText(QStringLiteral("新建参数")), row1);
    form->addRow(trText(QStringLiteral("锁键名")), lockKeyInput_);
    form->addRow(trText(QStringLiteral("锁值")), lockValueInput_);
    oLayout->addLayout(form);

    auto *tip = new QLabel(trText(QStringLiteral("提示：所有 curl 命令均引用环境变量 CONSUL_HTTP_TOKEN，不包含明文令牌。")), opsCard);
    tip->setProperty("muted", true);
    tip->setWordWrap(true);
    oLayout->addWidget(tip);

    auto *bRow = new QHBoxLayout();
    auto *prevCreateBtn = makeBtn(trText(QStringLiteral("预览创建 Session")), opsCard, QStringLiteral("consulPreviewSessionCreateBtn"));
    auto *prevDestroyBtn = makeBtn(trText(QStringLiteral("预览销毁 Session")), opsCard, QStringLiteral("consulPreviewSessionDestroyBtn"));
    auto *prevAcquireBtn = makeBtn(trText(QStringLiteral("预览获取锁")), opsCard, QStringLiteral("consulPreviewLockAcquireBtn"));
    auto *prevReleaseBtn = makeBtn(trText(QStringLiteral("预览释放锁")), opsCard, QStringLiteral("consulPreviewLockReleaseBtn"));
    connect(prevCreateBtn, &PushButton::clicked, this, [this] { previewSessionCreateScript(); });
    connect(prevDestroyBtn, &PushButton::clicked, this, [this] { previewSessionDestroyScript(); });
    connect(prevAcquireBtn, &PushButton::clicked, this, [this] { previewLockAcquireScript(); });
    connect(prevReleaseBtn, &PushButton::clicked, this, [this] { previewLockReleaseScript(); });
    bRow->addStretch(1);
    bRow->addWidget(prevCreateBtn);
    bRow->addWidget(prevDestroyBtn);
    bRow->addWidget(prevAcquireBtn);
    bRow->addWidget(prevReleaseBtn);
    oLayout->addLayout(bRow);
    pageLayout->addWidget(opsCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ConsulToolsDialog::buildAclClusterPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(2, 2, 6, 2);
    pageLayout->setSpacing(10);

    // Card 1: ACL & Intentions Audit
    auto *aclCard = makeCard(container);
    auto *aLayout = makeCardLayout(aclCard, trText(QStringLiteral("ACL 审计与 Intentions 检查")));
    aclSelfSummaryLabel_ = new QLabel(trText(QStringLiteral("点击“读取当前令牌”可通过现有 Consul 会话核验权限（不回显 SecretID）")), aclCard);
    aclSelfSummaryLabel_->setProperty("muted", true);
    aclSelfSummaryLabel_->setWordWrap(true);
    aLayout->addWidget(aclSelfSummaryLabel_);

    auto *aBtnRow = new QHBoxLayout();
    aclSelfBtn_ = makeBtn(trText(QStringLiteral("读取当前令牌")), aclCard, QStringLiteral("consulAclSelfBtn"), true);
    aclPoliciesBtn_ = makeBtn(trText(QStringLiteral("列出 ACL 策略")), aclCard, QStringLiteral("consulAclPoliciesBtn"));
    auto *intentionsBtn = makeBtn(trText(QStringLiteral("预览 Intentions 审计脚本")), aclCard, QStringLiteral("consulPreviewIntentionsBtn"));
    auto *aclAuditBtn = makeBtn(trText(QStringLiteral("预览 ACL 审计脚本")), aclCard, QStringLiteral("consulPreviewAclAuditBtn"));
    auto *clusterBtn = makeBtn(trText(QStringLiteral("预览集群巡检脚本")), aclCard, QStringLiteral("consulPreviewClusterHealthBtn"));
    connect(aclSelfBtn_, &PushButton::clicked, this, [this] { onLoadAclSelf(); });
    connect(aclPoliciesBtn_, &PushButton::clicked, this, [this] { onLoadAclPolicies(); });
    connect(intentionsBtn, &PushButton::clicked, this, [this] { previewIntentionsAuditScript(); });
    connect(aclAuditBtn, &PushButton::clicked, this, [this] { previewAclAuditScript(); });
    connect(clusterBtn, &PushButton::clicked, this, [this] { previewClusterHealthScript(); });
    aBtnRow->addWidget(aclSelfBtn_);
    aBtnRow->addWidget(aclPoliciesBtn_);
    aBtnRow->addStretch(1);
    aBtnRow->addWidget(intentionsBtn);
    aBtnRow->addWidget(aclAuditBtn);
    aBtnRow->addWidget(clusterBtn);
    aLayout->addLayout(aBtnRow);
    pageLayout->addWidget(aclCard);

    // Card 2: Snapshot CLI Wizard
    auto *snapCard = makeCard(container);
    auto *sLayout = makeCardLayout(snapCard, trText(QStringLiteral("Consul 快照 CLI 向导（save / restore / inspect）")));
    auto *form = new QFormLayout();
    form->setSpacing(8);
    snapshotPathInput_ = makeField(trText(QStringLiteral("例如 ./backup/consul.snap")), snapCard,
                                   QStringLiteral("./consul-backup.snap"), QStringLiteral("consulSnapshotPathInput"));
    snapshotDcInput_ = makeField(trText(QStringLiteral("可选，留空为默认数据中心")), snapCard);
    snapshotCaFileInput_ = makeField(trText(QStringLiteral("可选，例如 /etc/consul/ca.pem")), snapCard);
    snapshotStaleCheck_ = new CheckBox(trText(QStringLiteral("允许 stale 读取（-stale）")), snapCard);
    snapshotVerifyTlsCheck_ = new CheckBox(trText(QStringLiteral("校验证书")), snapCard);
    snapshotVerifyTlsCheck_->setChecked(true);

    auto *optRow = new QHBoxLayout();
    optRow->addWidget(snapshotStaleCheck_);
    optRow->addWidget(snapshotVerifyTlsCheck_);
    optRow->addStretch(1);

    form->addRow(trText(QStringLiteral("快照文件")), snapshotPathInput_);
    form->addRow(trText(QStringLiteral("数据中心")), snapshotDcInput_);
    form->addRow(QStringLiteral("CA File"), snapshotCaFileInput_);
    form->addRow(trText(QStringLiteral("选项")), optRow);
    sLayout->addLayout(form);

    auto *tip = new QLabel(trText(QStringLiteral("安全提示：命令模板始终使用 CONSUL_HTTP_TOKEN 环境变量占位符，绝不写入明文令牌。")), snapCard);
    tip->setProperty("muted", true);
    tip->setWordWrap(true);
    sLayout->addWidget(tip);

    auto *sBtnRow = new QHBoxLayout();
    auto *saveBtn = makeBtn(trText(QStringLiteral("预览 save 命令")), snapCard, QStringLiteral("consulPreviewSnapSaveBtn"), true);
    auto *restoreBtn = makeBtn(trText(QStringLiteral("预览 restore 命令")), snapCard, QStringLiteral("consulPreviewSnapRestoreBtn"));
    auto *inspectBtn = makeBtn(trText(QStringLiteral("预览 inspect 命令")), snapCard, QStringLiteral("consulPreviewSnapInspectBtn"));
    connect(saveBtn, &PushButton::clicked, this, [this] { previewSnapshotSaveScript(); });
    connect(restoreBtn, &PushButton::clicked, this, [this] { previewSnapshotRestoreScript(); });
    connect(inspectBtn, &PushButton::clicked, this, [this] { previewSnapshotInspectScript(); });
    sBtnRow->addStretch(1);
    sBtnRow->addWidget(saveBtn);
    sBtnRow->addWidget(restoreBtn);
    sBtnRow->addWidget(inspectBtn);
    sLayout->addLayout(sBtnRow);
    pageLayout->addWidget(snapCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ConsulToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("consulToolsConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *ConsulToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("consulToolsStatusLabel"));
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

void ConsulToolsDialog::refreshThemeStyles() {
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
    recolorSemanticTables();
}

void ConsulToolsDialog::recolorSemanticTables() {
    const auto &colors = activeThemeSpec().colors;
    const QColor okColor(colors.success);
    const QColor warnColor(colors.warning);
    const QColor errColor(colors.danger);

    if (diffTable_) {
        for (int r = 0; r < diffTable_->rowCount() && r < int(lastDiffReport_.entries.size()); ++r) {
            if (auto *item = diffTable_->item(r, 0)) {
                const auto kind = lastDiffReport_.entries.at(r).kind;
                if (kind == ConsulKvDiffKind::Added)
                    item->setForeground(okColor);
                else if (kind == ConsulKvDiffKind::Removed)
                    item->setForeground(errColor);
                else if (kind == ConsulKvDiffKind::Modified)
                    item->setForeground(warnColor);
            }
        }
    }
    if (healthChecksTable_) {
        for (int r = 0; r < healthChecksTable_->rowCount() && r < int(lastHealthReport_.checks.size()); ++r) {
            if (auto *item = healthChecksTable_->item(r, 0)) {
                const QString st = lastHealthReport_.checks.at(r).status.toLower();
                if (st == QStringLiteral("passing"))
                    item->setForeground(okColor);
                else if (st == QStringLiteral("warning"))
                    item->setForeground(warnColor);
                else
                    item->setForeground(errColor);
            }
        }
    }
}

void ConsulToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int ConsulToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString ConsulToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void ConsulToolsDialog::setSnapshotInputs(const QString &prefix,
                                          const QString &dc,
                                          const QString &baselineJson,
                                          const QString &targetJson) {
    if (kvPrefixInput_)
        kvPrefixInput_->setText(prefix);
    if (kvDcInput_ && !dc.isEmpty())
        kvDcInput_->setText(dc);
    if (diffBaselineInput_ && !baselineJson.isEmpty())
        diffBaselineInput_->setPlainText(baselineJson);
    if (diffTargetInput_ && !targetJson.isEmpty())
        diffTargetInput_->setPlainText(targetJson);
}

void ConsulToolsDialog::setTxnInputs(const QString &verb,
                                     const QString &key,
                                     const QString &value,
                                     quint64 flags,
                                     quint64 index) {
    if (txnVerbSelect_) {
        const int idx = txnVerbSelect_->findData(verb);
        if (idx >= 0)
            txnVerbSelect_->setCurrentIndex(idx);
    }
    if (txnKeyInput_)
        txnKeyInput_->setText(key);
    if (txnValueInput_)
        txnValueInput_->setText(value);
    if (txnFlagsInput_)
        txnFlagsInput_->setText(QString::number(flags));
    if (txnIndexInput_)
        txnIndexInput_->setText(QString::number(index));
}

void ConsulToolsDialog::setSessionInputs(const QString &sessionId,
                                         const QString &lockKey,
                                         const QString &lockValue,
                                         const QString &name,
                                         const QString &node,
                                         const QString &ttl,
                                         const QString &behavior,
                                         int lockDelaySec) {
    if (sessionIdInput_)
        sessionIdInput_->setText(sessionId);
    if (lockKeyInput_)
        lockKeyInput_->setText(lockKey);
    if (lockValueInput_)
        lockValueInput_->setText(lockValue);
    if (sessionNameInput_)
        sessionNameInput_->setText(name);
    if (sessionNodeInput_)
        sessionNodeInput_->setText(node);
    if (sessionTtlInput_)
        sessionTtlInput_->setText(ttl);
    if (sessionBehaviorSelect_) {
        const int idx = sessionBehaviorSelect_->findData(behavior);
        if (idx >= 0)
            sessionBehaviorSelect_->setCurrentIndex(idx);
    }
    if (sessionLockDelaySpin_)
        sessionLockDelaySpin_->setValue(lockDelaySec);
}

void ConsulToolsDialog::setSnapshotCliInputs(const QString &snapshotPath,
                                             const QString &dc,
                                             bool stale,
                                             bool verifyTls) {
    if (snapshotPathInput_)
        snapshotPathInput_->setText(snapshotPath);
    if (snapshotDcInput_)
        snapshotDcInput_->setText(dc);
    if (snapshotStaleCheck_)
        snapshotStaleCheck_->setChecked(stale);
    if (snapshotVerifyTlsCheck_)
        snapshotVerifyTlsCheck_->setChecked(verifyTls);
}

void ConsulToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void ConsulToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void ConsulToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void ConsulToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const btns[] = {refreshStatusBtn_, kvScanKeysBtn_, kvLoadListBtn_, aclSelfBtn_, aclPoliciesBtn_};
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

void ConsulToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void ConsulToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<ConsulToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<ConsulToolsDialog> self(this);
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

void ConsulToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void ConsulToolsDialog::runLiveCommand(const QString &taskLabel,
                                       const QString &title,
                                       const QJsonObject &command,
                                       int maxRows,
                                       std::function<void(const QueryResult &)> onSuccess) {
    const QString cmdText = QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact));
    appendConsole(QStringLiteral("// %1\n%2").arg(title, cmdText));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::clamp(maxRows, 1, 2000), 4 * 1024 * 1024, 65536};
    startWorker(taskLabel, [prof, command, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<ConsulToolsDialog> self) mutable {
        const QueryResult res = consulDbaExecuteCommand(prof, command, cancel, limits);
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

void ConsulToolsDialog::previewBlock(const QString &title, const QString &body, const QString &statusMsg) {
    appendConsole(QStringLiteral("# %1\n%2").arg(title, body));
    setStatusMessage(statusMsg);
}

ConsulSnapshotCliOptions ConsulToolsDialog::currentSnapshotCliOptions() const {
    ConsulSnapshotCliOptions opts;
    opts.snapshotPath = snapshotPathInput_ ? snapshotPathInput_->text().trimmed() : QString{};
    opts.datacenter = snapshotDcInput_ ? snapshotDcInput_->text().trimmed() : QString{};
    opts.caFile = snapshotCaFileInput_ ? snapshotCaFileInput_->text().trimmed() : QString{};
    opts.stale = snapshotStaleCheck_ && snapshotStaleCheck_->isChecked();
    opts.verifyTls = !snapshotVerifyTlsCheck_ || snapshotVerifyTlsCheck_->isChecked();
    return opts;
}

QVector<ConsulTxnKvOp> ConsulToolsDialog::currentTxnOps() const {
    ConsulTxnKvOp op;
    op.verb = txnVerbSelect_ ? txnVerbSelect_->currentData().toString() : QStringLiteral("set");
    op.key = txnKeyInput_ ? txnKeyInput_->text().trimmed() : QString{};
    op.value = txnValueInput_ ? txnValueInput_->text() : QString{};
    op.flags = parseUiUint64(txnFlagsInput_, QStringLiteral("Flags"));
    op.index = parseUiUint64(txnIndexInput_, QStringLiteral("Index"));
    return QVector<ConsulTxnKvOp>{op};
}

void ConsulToolsDialog::previewKvKeysCommand() {
    try { previewBlock(QStringLiteral("KV keys command"), QString::fromUtf8(QJsonDocument(buildConsulKvKeysCommand(kvPrefixInput_->text(), kvDcInput_->text(), kvNsInput_->text(), kvPartitionInput_->text())).toJson(QJsonDocument::Compact)), trText(QStringLiteral("已生成 KV keys 命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewKvListCommand() {
    try { previewBlock(QStringLiteral("KV list command"), QString::fromUtf8(QJsonDocument(buildConsulKvListCommand(kvPrefixInput_->text(), kvDcInput_->text(), kvNsInput_->text(), kvPartitionInput_->text())).toJson(QJsonDocument::Compact)), trText(QStringLiteral("已生成 KV list 命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewSnapshotJsonExport() {
    try {
        ConsulKvSnapshot snap = lastKvSnapshot_;
        snap.prefix = kvPrefixInput_ ? kvPrefixInput_->text().trimmed() : snap.prefix;
        snap.datacenter = kvDcInput_ ? kvDcInput_->text().trimmed() : snap.datacenter;
        previewBlock(QStringLiteral("KV snapshot (JSON)"), exportConsulKvSnapshotJson(snap), trText(QStringLiteral("已生成 JSON 快照预览（%1 项）")).arg(int(snap.entries.size())));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewSnapshotYamlExport() {
    try {
        ConsulKvSnapshot snap = lastKvSnapshot_;
        snap.prefix = kvPrefixInput_ ? kvPrefixInput_->text().trimmed() : snap.prefix;
        snap.datacenter = kvDcInput_ ? kvDcInput_->text().trimmed() : snap.datacenter;
        previewBlock(QStringLiteral("KV snapshot (YAML)"), exportConsulKvSnapshotYaml(snap), trText(QStringLiteral("已生成 YAML 快照预览（%1 项）")).arg(int(snap.entries.size())));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewSnapshotDiff() {
    try {
        const ConsulKvSnapshot base = parseConsulKvSnapshotJson(diffBaselineInput_->toPlainText());
        const ConsulKvSnapshot target = parseConsulKvSnapshotJson(diffTargetInput_->toPlainText());
        lastDiffReport_ = diffConsulKvSnapshots(base, target);
        populateDiffTable(lastDiffReport_);
        const QString summary = formatConsulKvDiffSummary(lastDiffReport_);
        if (diffSummaryLabel_) diffSummaryLabel_->setText(summary);
        QStringList lines{summary};
        for (int i = 0; i < int(lastDiffReport_.entries.size()); ++i) {
            const auto &e = lastDiffReport_.entries.at(i);
            lines.append(QStringLiteral("[%1] %2").arg(diffKindLabel(e.kind), e.key));
            for (int l = 0; l < int(e.lineDiff.size()); ++l)
                lines.append(QStringLiteral("  %1 %2").arg(e.lineDiff.at(l).marker).arg(e.lineDiff.at(l).text));
        }
        previewBlock(QStringLiteral("KV snapshot diff"), lines.join(QLatin1Char('\n')), summary);
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewTxnCommand() {
    try {
        const auto ops = currentTxnOps();
        previewBlock(QStringLiteral("/v1/txn payload & curl"), buildConsulTxnPayload(ops) + QStringLiteral("\n\n") + buildConsulTxnCurl(profile_, ops, kvDcInput_->text()), trText(QStringLiteral("已生成原子事务 JSON 与 curl 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewHealthChecksScript() {
    try {
        const QString state = healthStateFilter_ ? healthStateFilter_->currentData().toString() : QStringLiteral("any");
        previewBlock(QStringLiteral("Consul health checks curl"), buildConsulHealthChecksCurl(profile_, healthServiceFilter_->text(), state, kvDcInput_->text()), trText(QStringLiteral("已生成健康检查 curl 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewCatalogServicesScript() {
    try { previewBlock(QStringLiteral("Consul catalog services curl"), buildConsulCatalogServicesCurl(profile_, kvDcInput_->text()), trText(QStringLiteral("已生成服务目录 curl 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewSessionListScript() {
    try { previewBlock(QStringLiteral("Consul session list curl"), buildConsulSessionListCurl(profile_, kvDcInput_->text()), trText(QStringLiteral("已生成 Session 列表 curl 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewSessionCreateScript() {
    try {
        const QString beh = sessionBehaviorSelect_ ? sessionBehaviorSelect_->currentData().toString() : QStringLiteral("release");
        previewBlock(QStringLiteral("Consul session create curl"), buildConsulSessionCreateCurl(profile_, sessionNameInput_->text(), sessionNodeInput_->text(), sessionTtlInput_->text(), beh, sessionLockDelaySpin_->value(), kvDcInput_->text()), trText(QStringLiteral("已生成创建 Session curl 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewSessionDestroyScript() {
    try { previewBlock(QStringLiteral("Consul session destroy curl"), buildConsulSessionDestroyCurl(profile_, sessionIdInput_->text(), kvDcInput_->text()), trText(QStringLiteral("已生成销毁 Session curl 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewLockAcquireScript() {
    try { previewBlock(QStringLiteral("Consul lock acquire curl"), buildConsulLockAcquireCurl(profile_, lockKeyInput_->text(), sessionIdInput_->text(), lockValueInput_->text(), kvDcInput_->text()), trText(QStringLiteral("已生成获取分布式锁 curl 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewLockReleaseScript() {
    try { previewBlock(QStringLiteral("Consul lock release curl"), buildConsulLockReleaseCurl(profile_, lockKeyInput_->text(), sessionIdInput_->text(), kvDcInput_->text()), trText(QStringLiteral("已生成释放分布式锁 curl 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ConsulToolsDialog::previewIntentionsAuditScript() {
    try { previewBlock(QStringLiteral("Consul Intentions audit script"), buildConsulIntentionsAuditScript(profile_, snapshotDcInput_->text()), trText(QStringLiteral("已生成 Intentions 审计脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewAclAuditScript() {
    try { previewBlock(QStringLiteral("Consul ACL audit script"), buildConsulAclAuditScript(profile_, snapshotDcInput_->text()), trText(QStringLiteral("已生成 ACL 审计脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewClusterHealthScript() {
    try { previewBlock(QStringLiteral("Consul cluster health script"), buildConsulClusterHealthScript(profile_, snapshotDcInput_->text()), trText(QStringLiteral("已生成集群健康巡检脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewSnapshotSaveScript() {
    try { previewBlock(QStringLiteral("consul snapshot save"), buildConsulSnapshotSaveCli(profile_, currentSnapshotCliOptions()), trText(QStringLiteral("已生成快照保存命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewSnapshotRestoreScript() {
    try { previewBlock(QStringLiteral("consul snapshot restore"), buildConsulSnapshotRestoreCli(profile_, currentSnapshotCliOptions()), trText(QStringLiteral("已生成快照恢复命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void ConsulToolsDialog::previewSnapshotInspectScript() {
    try { previewBlock(QStringLiteral("consul snapshot inspect"), buildConsulSnapshotInspectCli(snapshotPathInput_->text()), trText(QStringLiteral("已生成快照检查命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ConsulToolsDialog::onScanKvKeys() {
    try {
        const QJsonObject cmd = buildConsulKvScanKeysCommand(
            kvPrefixInput_->text(), kvDcInput_->text(), kvNsInput_->text(), kvPartitionInput_->text());
        runLiveCommand(trText(QStringLiteral("正在扫描 KV 键列表")), QStringLiteral("scanKeys"), cmd, 2000,
                       [this](const QueryResult &res) {
            kvTable_->setRowCount(int(res.rows.size()));
            for (int r = 0; r < int(res.rows.size()); ++r)
                setRowValues(kvTable_, r, QStringList{res.rows.at(r).value(0).toString(), QString{}, QString{}, QString{}, QString{}});
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(formatErrorSummary(res));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ConsulToolsDialog::onLoadKvSnapshot() {
    try {
        const QString prefix = kvPrefixInput_->text();
        const QString dc = kvDcInput_->text();
        const QJsonObject cmd = buildConsulKvListCommand(prefix, dc, kvNsInput_->text(), kvPartitionInput_->text());
        runLiveCommand(trText(QStringLiteral("正在加载 KV 快照")), QStringLiteral("list"), cmd, 2000,
                       [this, prefix, dc](const QueryResult &res) {
            lastKvSnapshot_ = parseConsulKvSnapshotFromQueryResult(res, prefix, dc);
            populateKvTable(lastKvSnapshot_);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条 KV 记录")).arg(int(lastKvSnapshot_.entries.size())));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ConsulToolsDialog::onLoadBaselineFromTable() {
    diffBaselineInput_->setPlainText(exportConsulKvSnapshotJson(lastKvSnapshot_));
    setStatusMessage(trText(QStringLiteral("已将当前 KV 快照载入 Diff 基线")));
}

void ConsulToolsDialog::onLoadTargetFromTable() {
    diffTargetInput_->setPlainText(exportConsulKvSnapshotJson(lastKvSnapshot_));
    setStatusMessage(trText(QStringLiteral("已将当前 KV 快照载入 Diff 目标")));
}

void ConsulToolsDialog::onAnalyzeHealthJson() {
    try {
        const auto checks = parseConsulHealthChecks(healthJsonInput_->toPlainText());
        lastHealthReport_ = analyzeConsulServiceHealth(checks);
        populateHealthTables(lastHealthReport_);
        const QString summary = trText(QStringLiteral("总检查 %1 · Passing %2 · Warning %3 · Critical %4 · 异常服务 %5"))
            .arg(lastHealthReport_.totalChecks)
            .arg(lastHealthReport_.passing)
            .arg(lastHealthReport_.warning)
            .arg(lastHealthReport_.critical)
            .arg(lastHealthReport_.degradedServices + lastHealthReport_.criticalServices);
        if (healthSummaryLabel_)
            healthSummaryLabel_->setText(summary);
        setStatusMessage(summary, lastHealthReport_.critical > 0 ? QStringLiteral("danger")
                                                                 : (lastHealthReport_.warning > 0 ? QStringLiteral("warning") : QString{}));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ConsulToolsDialog::onParseSessionsJson() {
    try {
        const auto sessions = parseConsulSessions(sessionJsonInput_->toPlainText());
        populateSessionsTable(sessions);
        if (!sessions.isEmpty() && sessionIdInput_ && sessionIdInput_->text().trimmed().isEmpty())
            sessionIdInput_->setText(sessions.at(0).id);
        setStatusMessage(trText(QStringLiteral("已解析 %1 个 Session")).arg(int(sessions.size())));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ConsulToolsDialog::onLoadAclSelf() {
    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("aclSelf"));
    runLiveCommand(trText(QStringLiteral("正在检测当前令牌")), QStringLiteral("aclSelf"), cmd, 5,
                   [this](const QueryResult &res) {
        const QString id = res.rows.value(0).value(0).toString();
        const QString desc = res.rows.value(0).value(2).toString();
        const QString text = trText(QStringLiteral("当前令牌 AccessorID：%1  ·  说明：%2"))
            .arg(id.isEmpty() ? QStringLiteral("-") : id, desc.isEmpty() ? QStringLiteral("-") : desc);
        if (aclSelfSummaryLabel_)
            aclSelfSummaryLabel_->setText(text);
        appendConsole(text);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(formatErrorSummary(res));
    });
}

void ConsulToolsDialog::onLoadAclPolicies() {
    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("aclList"));
    cmd.insert(QStringLiteral("resource"), QStringLiteral("policy"));
    runLiveCommand(trText(QStringLiteral("正在读取 ACL 策略")), QStringLiteral("aclList policy"), cmd, 500,
                   [this](const QueryResult &res) {
        QStringList lines;
        lines.append(trText(QStringLiteral("ACL 策略数量：%1")).arg(int(res.rows.size())));
        for (int r = 0; r < int(res.rows.size()); ++r) {
            lines.append(QStringLiteral("- %1 (%2)")
                .arg(res.rows.at(r).value(1).toString(), res.rows.at(r).value(0).toString()));
        }
        appendConsole(lines.join(QLatin1Char('\n')));
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(formatErrorSummary(res));
    });
}

void ConsulToolsDialog::populateKvTable(const ConsulKvSnapshot &snapshot) {
    kvTable_->setRowCount(int(snapshot.entries.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter
    };
    for (int r = 0; r < int(snapshot.entries.size()); ++r) {
        const auto &e = snapshot.entries.at(r);
        const QString displayVal = e.isBinary ? trText(QStringLiteral("<二进制 base64:%1>")).arg(int(e.valueBase64.size())) : e.value;
        setRowValues(kvTable_, r, QStringList{e.key, displayVal, QString::number(e.flags), QString::number(e.modifyIndex), e.session}, aligns);
    }
}

void ConsulToolsDialog::populateDiffTable(const ConsulKvDiffReport &report) {
    diffTable_->setRowCount(int(report.entries.size()));
    for (int r = 0; r < int(report.entries.size()); ++r) {
        const auto &e = report.entries.at(r);
        const QString flagsStr = e.flagsChanged
            ? QStringLiteral("%1 -> %2").arg(e.oldFlags).arg(e.newFlags)
            : QString::number(e.newFlags > 0 ? e.newFlags : e.oldFlags);
        setRowValues(diffTable_, r, QStringList{diffKindLabel(e.kind), e.key, e.oldValue, e.newValue, flagsStr});
    }
    recolorSemanticTables();
}

void ConsulToolsDialog::populateHealthTables(const ConsulClusterHealthReport &report) {
    healthServicesTable_->setRowCount(int(report.services.size()));
    const QVector<Qt::Alignment> svcAligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter
    };
    for (int r = 0; r < int(report.services.size()); ++r) {
        const auto &s = report.services.at(r);
        setRowValues(healthServicesTable_, r, QStringList{
            s.serviceName, QString::number(s.totalChecks), QString::number(s.passing),
            QString::number(s.warning), QString::number(s.critical), s.nodes.join(QStringLiteral(", "))
        }, svcAligns);
    }

    healthChecksTable_->setRowCount(int(report.checks.size()));
    for (int r = 0; r < int(report.checks.size()); ++r) {
        const auto &c = report.checks.at(r);
        setRowValues(healthChecksTable_, r, QStringList{
            c.status, c.serviceName.isEmpty() ? trText(QStringLiteral("(节点)")) : c.serviceName,
            c.node, c.checkId, c.output.trimmed()
        });
    }
    recolorSemanticTables();
}

void ConsulToolsDialog::populateSessionsTable(const QVector<ConsulSessionInfo> &sessions) {
    sessionsTable_->setRowCount(int(sessions.size()));
    for (int r = 0; r < int(sessions.size()); ++r) {
        const auto &s = sessions.at(r);
        QStringList checks;
        for (int i = 0; i < int(s.nodeChecks.size()); ++i)
            checks.append(s.nodeChecks.at(i));
        for (int i = 0; i < int(s.serviceChecks.size()); ++i)
            checks.append(s.serviceChecks.at(i));
        setRowValues(sessionsTable_, r, QStringList{
            s.id, s.name, s.node, s.behavior, s.ttl,
            QString::number(s.lockDelaySec, 'f', 1), checks.join(QStringLiteral(", "))
        });
    }
}

} // namespace quesail::ui
