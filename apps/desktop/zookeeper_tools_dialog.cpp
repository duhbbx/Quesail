// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "zookeeper_tools_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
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

PushButton *makeBtn(const QString &text,
                    QWidget *parent,
                    const QString &objName = {},
                    bool primary = false) {
    auto *btn = new PushButton(text, parent);
    if (!objName.isEmpty())
        btn->setObjectName(objName);
    if (primary)
        btn->setProperty("primary", true);
    return btn;
}

NumberInput *makeSpin(int minVal,
                      int maxVal,
                      int val,
                      QWidget *parent,
                      const QString &suffix = {},
                      const QString &objName = {}) {
    auto *spin = new NumberInput(parent);
    if (!objName.isEmpty())
        spin->setObjectName(objName);
    spin->setRange(minVal, maxVal);
    spin->setValue(val);
    if (!suffix.isEmpty())
        spin->setSuffix(suffix);
    return spin;
}

TextInput *makeField(const QString &placeholder,
                     QWidget *parent,
                     const QString &text = {},
                     const QString &objName = {}) {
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
        item->setTextAlignment(c < int(aligns.size()) ? aligns.at(c)
                                                      : (Qt::AlignLeft | Qt::AlignVCenter));
        table->setItem(row, c, item);
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty()
        ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const int port = profile.port > 0 ? profile.port : 2181;
    const QString chroot = profile.database.trimmed().isEmpty()
        ? QStringLiteral("/") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed().isEmpty()
        ? trText(QStringLiteral("匿名")) : profile.user.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4  ·  %5")
        .arg(name, host).arg(port).arg(chroot, user);
}

QString diffKindText(ZkDiffKind kind) {
    switch (kind) {
    case ZkDiffKind::Added: return trText(QStringLiteral("新增"));
    case ZkDiffKind::Removed: return trText(QStringLiteral("删除"));
    case ZkDiffKind::ModifiedData: return trText(QStringLiteral("数据变更"));
    case ZkDiffKind::ModifiedAcl: return trText(QStringLiteral("ACL 变更"));
    case ZkDiffKind::ModifiedBoth: return trText(QStringLiteral("数据与 ACL"));
    }
    return trText(QStringLiteral("变更"));
}

QString severityText(ZkHealthSeverity severity) {
    switch (severity) {
    case ZkHealthSeverity::Ok: return trText(QStringLiteral("正常"));
    case ZkHealthSeverity::Warning: return trText(QStringLiteral("告警"));
    case ZkHealthSeverity::Critical: return trText(QStringLiteral("严重"));
    }
    return trText(QStringLiteral("未知"));
}

QString severityBadgeKind(ZkHealthSeverity severity) {
    switch (severity) {
    case ZkHealthSeverity::Ok: return QStringLiteral("success");
    case ZkHealthSeverity::Warning: return QStringLiteral("warning");
    case ZkHealthSeverity::Critical: return QStringLiteral("danger");
    }
    return QStringLiteral("default");
}

QString previewBytesInline(const QByteArray &bytes, bool isNullData) {
    if (isNullData)
        return QStringLiteral("<null>");
    if (bytes.isEmpty())
        return QStringLiteral("<empty>");
    const QByteArray slice = bytes.size() > 80 ? bytes.left(80) : bytes;
    QString text = QString::fromUtf8(slice);
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    return text;
}

} // namespace

ZooKeeperToolsDialog::ZooKeeperToolsDialog(const ConnectionProfile &profile,
                                           QWidget *parent,
                                           int initialTab,
                                           const QString &initialPath)
    : Dialog(parent),
      profile_(profile),
      initialPath_(normalizeZkPath(
          !initialPath.trimmed().isEmpty()
              ? initialPath
              : (profile.database.trimmed().isEmpty() ? QStringLiteral("/") : profile.database))) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("zkToolsDialog"));
    setWindowTitle(trText(QStringLiteral("ZooKeeper 运维与排查工具箱")));
    resize(1040, 720);
    setMinimumSize(880, 600);
    buildUi(initialTab);
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

ZooKeeperToolsDialog::~ZooKeeperToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void ZooKeeperToolsDialog::buildUi(int initialTab) {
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
    sidebar_->setObjectName(QStringLiteral("zkToolsSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("ZNode 快照与 Diff")),
        trText(QStringLiteral("临时节点与分布式锁")),
        trText(QStringLiteral("ACL 权限矩阵")),
        trText(QStringLiteral("四字命令与集群运维"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("zkToolsPages"));
    pages_->addWidget(buildSnapshotPage());
    pages_->addWidget(buildLockInspectorPage());
    pages_->addWidget(buildAclMatrixPage());
    pages_->addWidget(buildFourLetterPage());
    topLayout->addWidget(pages_, 1);
    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);

    const int clampedTab = std::max(0, std::min(initialTab, pages_->count() - 1));
    sidebar_->setCurrentRow(clampedTab);
    pages_->setCurrentIndex(clampedTab);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{510, 140});
    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *ZooKeeperToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *ZooKeeperToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *ZooKeeperToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *ZooKeeperToolsDialog::buildHeaderCard() {
    auto *card = makeCard(this);
    auto *layout = new QHBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);

    auto *iconLabel = new QLabel(card);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setPixmap(databaseIcon(DatabaseKind::ZooKeeper).pixmap(28, 28));
    layout->addWidget(iconLabel);

    auto *textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(2);
    auto *title = new QLabel(trText(QStringLiteral("ZooKeeper 运维与排查工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(QStringLiteral("Apache ZooKeeper"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("zkToolsEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("zkToolsStatusBadge"));
    refreshStatusBtn_ = makeBtn(trText(QStringLiteral("刷新状态")), card,
                                QStringLiteral("zkToolsRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *ZooKeeperToolsDialog::buildSnapshotPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *exportCard = makeCard(container);
    auto *eLayout = makeCardLayout(exportCard, trText(QStringLiteral("ZNode 子树 JSON 快照导出与导入")));
    auto *row = new QHBoxLayout();
    row->setSpacing(8);
    snapRootInput_ = makeField(QStringLiteral("/"), exportCard, initialPath_,
                               QStringLiteral("zkSnapRootInput"));
    snapRootInput_->setProperty("i18nSkip", true);
    snapMaxNodesSpin_ = makeSpin(1, 2000, 250, exportCard);
    snapMaxDepthSpin_ = makeSpin(0, 16, 6, exportCard);
    row->addWidget(new QLabel(trText(QStringLiteral("根路径")), exportCard));
    row->addWidget(snapRootInput_, 1);
    row->addWidget(new QLabel(trText(QStringLiteral("节点上限")), exportCard));
    row->addWidget(snapMaxNodesSpin_);
    row->addWidget(new QLabel(trText(QStringLiteral("最大深度")), exportCard));
    row->addWidget(snapMaxDepthSpin_);
    eLayout->addLayout(row);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *previewBtn = makeBtn(trText(QStringLiteral("预览采样命令")), exportCard,
                               QStringLiteral("zkSnapPreviewCmdBtn"));
    snapExportLiveBtn_ = makeBtn(trText(QStringLiteral("导出实时子树")), exportCard,
                                 QStringLiteral("zkSnapExportLiveBtn"), true);
    auto *saveBtn = makeBtn(trText(QStringLiteral("保存基线文件")), exportCard);
    connect(previewBtn, &PushButton::clicked, this, [this] { previewSnapshotCommand(); });
    connect(snapExportLiveBtn_, &PushButton::clicked, this, [this] { onExportLiveSnapshot(); });
    connect(saveBtn, &PushButton::clicked, this, [this] { onExportSnapshotToFile(); });
    btnRow->addStretch(1);
    btnRow->addWidget(previewBtn);
    btnRow->addWidget(saveBtn);
    btnRow->addWidget(snapExportLiveBtn_);
    eLayout->addLayout(btnRow);
    pageLayout->addWidget(exportCard);

    auto *diffCard = makeCard(container);
    auto *dLayout = makeCardLayout(diffCard, trText(QStringLiteral("路径 Diff 对比（基线 vs 目标快照）")));
    auto *editorsRow = new QHBoxLayout();
    editorsRow->setSpacing(10);

    auto *leftCol = new QVBoxLayout();
    auto *leftHeader = new QHBoxLayout();
    leftHeader->addWidget(new QLabel(trText(QStringLiteral("基线快照 JSON")), diffCard), 1);
    auto *importLeftBtn = makeBtn(trText(QStringLiteral("导入文件")), diffCard);
    leftHeader->addWidget(importLeftBtn);
    leftCol->addLayout(leftHeader);
    snapLeftEdit_ = new MultiLineInput(diffCard);
    snapLeftEdit_->setObjectName(QStringLiteral("zkSnapLeftEdit"));
    snapLeftEdit_->setProperty("i18nSkip", true);
    snapLeftEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    snapLeftEdit_->setMinimumHeight(110);
    leftCol->addWidget(snapLeftEdit_);

    auto *rightCol = new QVBoxLayout();
    auto *rightHeader = new QHBoxLayout();
    rightHeader->addWidget(new QLabel(trText(QStringLiteral("目标快照 JSON")), diffCard), 1);
    auto *importRightBtn = makeBtn(trText(QStringLiteral("导入文件")), diffCard);
    rightHeader->addWidget(importRightBtn);
    rightCol->addLayout(rightHeader);
    snapRightEdit_ = new MultiLineInput(diffCard);
    snapRightEdit_->setObjectName(QStringLiteral("zkSnapRightEdit"));
    snapRightEdit_->setProperty("i18nSkip", true);
    snapRightEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    snapRightEdit_->setMinimumHeight(110);
    rightCol->addWidget(snapRightEdit_);

    connect(importLeftBtn, &PushButton::clicked, this, [this] {
        onImportJsonInto(snapLeftEdit_, trText(QStringLiteral("选择基线快照 JSON")));
    });
    connect(importRightBtn, &PushButton::clicked, this, [this] {
        onImportJsonInto(snapRightEdit_, trText(QStringLiteral("选择目标快照 JSON")));
    });
    editorsRow->addLayout(leftCol, 1);
    editorsRow->addLayout(rightCol, 1);
    dLayout->addLayout(editorsRow);

    auto *cmpRow = new QHBoxLayout();
    diffSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未执行路径对比")), diffCard);
    diffSummaryLabel_->setObjectName(QStringLiteral("zkDiffSummaryLabel"));
    diffSummaryLabel_->setProperty("muted", true);
    auto *compareBtn = makeBtn(trText(QStringLiteral("对比差异")), diffCard,
                               QStringLiteral("zkSnapDiffBtn"), true);
    connect(compareBtn, &PushButton::clicked, this, [this] { onCompareSnapshots(); });
    cmpRow->addWidget(diffSummaryLabel_, 1);
    cmpRow->addWidget(compareBtn);
    dLayout->addLayout(cmpRow);

    diffTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("变更类型")), trText(QStringLiteral("节点路径")),
                    trText(QStringLiteral("变更摘要")), trText(QStringLiteral("基线数据")),
                    trText(QStringLiteral("目标数据"))},
        QVector<int>{90, 210, 210, 130, 130}, QStringLiteral("zkDiffTable"), diffCard);
    diffTable_->setMinimumHeight(140);
    dLayout->addWidget(diffTable_);
    pageLayout->addWidget(diffCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ZooKeeperToolsDialog::buildLockInspectorPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *scanCard = makeCard(container);
    auto *sLayout = makeCardLayout(scanCard, trText(QStringLiteral("临时节点与分布式锁检查器")));
    auto *row = new QHBoxLayout();
    row->setSpacing(8);
    lockRootInput_ = makeField(QStringLiteral("/"), scanCard, initialPath_,
                               QStringLiteral("zkLockRootInput"));
    lockRootInput_->setProperty("i18nSkip", true);
    lockMaxNodesSpin_ = makeSpin(1, 2000, 300, scanCard);
    auto *previewBtn = makeBtn(trText(QStringLiteral("预览扫描命令")), scanCard,
                               QStringLiteral("zkLockPreviewBtn"));
    auto *fromSnapBtn = makeBtn(trText(QStringLiteral("分析当前基线 JSON")), scanCard);
    lockScanLiveBtn_ = makeBtn(trText(QStringLiteral("扫描实时节点")), scanCard,
                               QStringLiteral("zkLockScanLiveBtn"), true);
    connect(previewBtn, &PushButton::clicked, this, [this] { previewLockScanCommand(); });
    connect(fromSnapBtn, &PushButton::clicked, this, [this] { onAnalyzeLocksFromSnapshot(); });
    connect(lockScanLiveBtn_, &PushButton::clicked, this, [this] { onScanLiveLocks(); });
    row->addWidget(new QLabel(trText(QStringLiteral("扫描根路径")), scanCard));
    row->addWidget(lockRootInput_, 1);
    row->addWidget(new QLabel(trText(QStringLiteral("节点上限")), scanCard));
    row->addWidget(lockMaxNodesSpin_);
    row->addWidget(previewBtn);
    row->addWidget(fromSnapBtn);
    row->addWidget(lockScanLiveBtn_);
    sLayout->addLayout(row);

    lockSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未执行临时节点与锁队列分析")), scanCard);
    lockSummaryLabel_->setObjectName(QStringLiteral("zkLockSummaryLabel"));
    lockSummaryLabel_->setProperty("muted", true);
    sLayout->addWidget(lockSummaryLabel_);
    pageLayout->addWidget(scanCard);

    auto *queueCard = makeCard(container);
    auto *qLayout = makeCardLayout(queueCard, trText(QStringLiteral("分布式锁队列（最小序号持有锁）")));
    lockQueuesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("父路径")), trText(QStringLiteral("锁前缀")),
                    trText(QStringLiteral("持锁节点")), trText(QStringLiteral("持锁会话")),
                    trText(QStringLiteral("总参与者")), trText(QStringLiteral("等待者"))},
        QVector<int>{170, 110, 220, 140, 80, 70}, QStringLiteral("zkLockQueuesTable"), queueCard);
    lockQueuesTable_->setMinimumHeight(140);
    qLayout->addWidget(lockQueuesTable_);
    pageLayout->addWidget(queueCard);

    auto *ephCard = makeCard(container);
    auto *eLayout = makeCardLayout(ephCard, trText(QStringLiteral("临时节点明细（ephemeralOwner != 0）")));
    ephemeralTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("节点路径")), trText(QStringLiteral("所属会话")),
                    trText(QStringLiteral("顺序节点")), trText(QStringLiteral("序号")),
                    trText(QStringLiteral("数据长度")), trText(QStringLiteral("数据预览"))},
        QVector<int>{230, 145, 75, 95, 75, 160}, QStringLiteral("zkEphemeralTable"), ephCard);
    ephemeralTable_->setMinimumHeight(160);
    eLayout->addWidget(ephemeralTable_);
    pageLayout->addWidget(ephCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ZooKeeperToolsDialog::buildAclMatrixPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *targetCard = makeCard(container);
    auto *tLayout = makeCardLayout(targetCard, trText(QStringLiteral("ACL 权限矩阵与 setAcl 脚本生成器")));
    auto *tRow = new QHBoxLayout();
    tRow->setSpacing(8);
    aclPathInput_ = makeField(QStringLiteral("/"), targetCard, initialPath_,
                              QStringLiteral("zkAclPathInput"));
    aclPathInput_->setProperty("i18nSkip", true);
    aclVersionSpin_ = makeSpin(-1, 2147483647, -1, targetCard);
    aclRecursiveCheck_ = new CheckBox(trText(QStringLiteral("递归 (-R)")), targetCard);
    aclLoadLiveBtn_ = makeBtn(trText(QStringLiteral("读取实时 ACL")), targetCard,
                              QStringLiteral("zkAclLoadLiveBtn"));
    connect(aclLoadLiveBtn_, &PushButton::clicked, this, [this] { onReadLiveAcl(); });
    tRow->addWidget(new QLabel(trText(QStringLiteral("节点路径")), targetCard));
    tRow->addWidget(aclPathInput_, 1);
    tRow->addWidget(new QLabel(trText(QStringLiteral("ACL 版本")), targetCard));
    tRow->addWidget(aclVersionSpin_);
    tRow->addWidget(aclRecursiveCheck_);
    tRow->addWidget(aclLoadLiveBtn_);
    tLayout->addLayout(tRow);

    auto *addRow = new QHBoxLayout();
    addRow->setSpacing(8);
    aclSchemeSelect_ = new Select(targetCard);
    aclSchemeSelect_->setObjectName(QStringLiteral("zkAclSchemeSelect"));
    aclSchemeSelect_->addItem(QStringLiteral("world"), QStringLiteral("world"));
    aclSchemeSelect_->addItem(QStringLiteral("ip"), QStringLiteral("ip"));
    aclSchemeSelect_->addItem(QStringLiteral("digest"), QStringLiteral("digest"));
    aclSchemeSelect_->addItem(QStringLiteral("auth"), QStringLiteral("auth"));
    aclIdInput_ = makeField(trText(QStringLiteral("anyone / IP / user:$ZK_DIGEST_CRED / 留空")),
                            targetCard, QStringLiteral("anyone"), QStringLiteral("zkAclIdInput"));
    aclIdInput_->setProperty("i18nSkip", true);
    connect(aclSchemeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        const QString scheme = aclSchemeSelect_->currentData().toString();
        if (scheme == QLatin1String("world"))
            aclIdInput_->setText(QStringLiteral("anyone"));
        else if (scheme == QLatin1String("auth"))
            aclIdInput_->clear();
        else if (scheme == QLatin1String("digest"))
            aclIdInput_->setText(QStringLiteral("app:$ZK_DIGEST_CRED"));
    });
    addRow->addWidget(new QLabel(trText(QStringLiteral("方案")), targetCard));
    addRow->addWidget(aclSchemeSelect_);
    addRow->addWidget(new QLabel(trText(QStringLiteral("主体")), targetCard));
    addRow->addWidget(aclIdInput_, 1);
    tLayout->addLayout(addRow);

    auto *permRow = new QHBoxLayout();
    permRow->setSpacing(12);
    aclCreateCheck_ = new CheckBox(QStringLiteral("CREATE (c)"), targetCard);
    aclDeleteCheck_ = new CheckBox(QStringLiteral("DELETE (d)"), targetCard);
    aclReadCheck_ = new CheckBox(QStringLiteral("READ (r)"), targetCard);
    aclWriteCheck_ = new CheckBox(QStringLiteral("WRITE (w)"), targetCard);
    aclAdminCheck_ = new CheckBox(QStringLiteral("ADMIN (a)"), targetCard);
    aclReadCheck_->setChecked(true);
    auto *addBtn = makeBtn(trText(QStringLiteral("添加条目")), targetCard,
                           QStringLiteral("zkAclAddBtn"), true);
    auto *rmBtn = makeBtn(trText(QStringLiteral("移除选中")), targetCard);
    connect(addBtn, &PushButton::clicked, this, [this] { onAddAclEntry(); });
    connect(rmBtn, &PushButton::clicked, this, [this] { onRemoveSelectedAclEntry(); });
    permRow->addWidget(aclCreateCheck_);
    permRow->addWidget(aclDeleteCheck_);
    permRow->addWidget(aclReadCheck_);
    permRow->addWidget(aclWriteCheck_);
    permRow->addWidget(aclAdminCheck_);
    permRow->addStretch(1);
    permRow->addWidget(rmBtn);
    permRow->addWidget(addBtn);
    tLayout->addLayout(permRow);

    aclTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("方案")), trText(QStringLiteral("主体")),
                    trText(QStringLiteral("权限字符串")), trText(QStringLiteral("位掩码")),
                    trText(QStringLiteral("ACL 表达式"))},
        QVector<int>{100, 210, 100, 80, 240}, QStringLiteral("zkAclTable"), targetCard);
    aclTable_->setMinimumHeight(160);
    tLayout->addWidget(aclTable_);

    auto *tip = new QLabel(
        trText(QStringLiteral("安全提示：生成的 zkCli setAcl 脚本中 digest 凭证始终使用 $ZK_DIGEST_CRED 环境变量占位符，绝不写入明文密码。")),
        targetCard);
    tip->setProperty("muted", true);
    tip->setWordWrap(true);
    tLayout->addWidget(tip);

    auto *actionRow = new QHBoxLayout();
    actionRow->addStretch(1);
    auto *previewJsonBtn = makeBtn(trText(QStringLiteral("预览在线 JSON 命令")), targetCard,
                                   QStringLiteral("zkAclPreviewJsonBtn"));
    auto *previewCliBtn = makeBtn(trText(QStringLiteral("预览 setAcl 脚本")), targetCard,
                                  QStringLiteral("zkAclPreviewCliBtn"), true);
    connect(previewJsonBtn, &PushButton::clicked, this, [this] { previewSetAclCommandJson(); });
    connect(previewCliBtn, &PushButton::clicked, this, [this] { previewSetAclScript(); });
    actionRow->addWidget(previewJsonBtn);
    actionRow->addWidget(previewCliBtn);
    tLayout->addLayout(actionRow);
    pageLayout->addWidget(targetCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ZooKeeperToolsDialog::buildFourLetterPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *diagCard = makeCard(container);
    auto *dLayout = makeCardLayout(diagCard, trText(QStringLiteral("四字命令解析与集群健康诊断")));
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(8);
    flwWordSelect_ = new Select(diagCard);
    flwWordSelect_->setObjectName(QStringLiteral("zkFlwWordSelect"));
    const QStringList words = QStringList{
        QStringLiteral("mntr"), QStringLiteral("stat"), QStringLiteral("ruok"),
        QStringLiteral("conf"), QStringLiteral("cons"), QStringLiteral("wchs"),
        QStringLiteral("srvr")
    };
    for (int i = 0; i < int(words.size()); ++i)
        flwWordSelect_->addItem(words.at(i), words.at(i));
    healthBadge_ = makeBadgeLabel(trText(QStringLiteral("待解析")), QStringLiteral("default"), diagCard);
    healthBadge_->setObjectName(QStringLiteral("zkHealthBadge"));
    auto *parseBtn = makeBtn(trText(QStringLiteral("解析并诊断")), diagCard,
                             QStringLiteral("zkFlwParseBtn"), true);
    connect(parseBtn, &PushButton::clicked, this, [this] { onParseFourLetter(); });
    topRow->addWidget(new QLabel(trText(QStringLiteral("命令字")), diagCard));
    topRow->addWidget(flwWordSelect_);
    topRow->addWidget(healthBadge_);
    topRow->addStretch(1);
    topRow->addWidget(parseBtn);
    dLayout->addLayout(topRow);

    flwInputEdit_ = new MultiLineInput(diagCard);
    flwInputEdit_->setObjectName(QStringLiteral("zkFlwInputEdit"));
    flwInputEdit_->setProperty("i18nSkip", true);
    flwInputEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    flwInputEdit_->setPlaceholderText(trText(QStringLiteral("粘贴 nc 输出的 mntr / stat / ruok / conf / cons / wchs / srvr 文本")));
    flwInputEdit_->setMinimumHeight(115);
    dLayout->addWidget(flwInputEdit_);

    healthSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未解析四字命令输出")), diagCard);
    healthSummaryLabel_->setObjectName(QStringLiteral("zkHealthSummaryLabel"));
    healthSummaryLabel_->setProperty("muted", true);
    healthSummaryLabel_->setWordWrap(true);
    dLayout->addWidget(healthSummaryLabel_);

    healthAlertsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("级别")), trText(QStringLiteral("诊断项")),
                    trText(QStringLiteral("说明"))},
        QVector<int>{85, 165, 420}, QStringLiteral("zkHealthAlertsTable"), diagCard);
    healthAlertsTable_->setMinimumHeight(120);
    dLayout->addWidget(healthAlertsTable_);
    pageLayout->addWidget(diagCard);

    auto *opsCard = makeCard(container);
    auto *oLayout = makeCardLayout(opsCard, trText(QStringLiteral("探针脚本与日志清理 (nc / zkCli.sh / zkCleanup.sh)")));
    auto *form = new QFormLayout();
    form->setSpacing(8);
    auto *hostRow = new QHBoxLayout();
    opsHostInput_ = makeField({}, opsCard,
                              profile_.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile_.host.trimmed());
    opsPortSpin_ = makeSpin(1, 65535, profile_.port > 0 ? profile_.port : 2181, opsCard);
    opsChrootInput_ = makeField(QStringLiteral("/"), opsCard, initialPath_);
    opsDigestAuthCheck_ = new CheckBox(trText(QStringLiteral("使用 digest 鉴权")), opsCard);
    opsDigestAuthCheck_->setChecked(!profile_.user.trimmed().isEmpty());
    hostRow->addWidget(opsHostInput_, 2);
    hostRow->addWidget(new QLabel(trText(QStringLiteral("端口")), opsCard));
    hostRow->addWidget(opsPortSpin_);
    hostRow->addWidget(new QLabel(QStringLiteral("chroot"), opsCard));
    hostRow->addWidget(opsChrootInput_, 1);
    hostRow->addWidget(opsDigestAuthCheck_);
    form->addRow(trText(QStringLiteral("连接目标")), hostRow);

    auto *cleanRow = new QHBoxLayout();
    cleanupDataDirInput_ = makeField({}, opsCard, QStringLiteral("/var/lib/zookeeper/data"));
    cleanupLogDirInput_ = makeField({}, opsCard, QStringLiteral("/var/lib/zookeeper/logs"));
    cleanupRetainSpin_ = makeSpin(3, 100, 5, opsCard);
    cleanRow->addWidget(cleanupDataDirInput_, 1);
    cleanRow->addWidget(new QLabel(QStringLiteral("dataLogDir"), opsCard));
    cleanRow->addWidget(cleanupLogDirInput_, 1);
    cleanRow->addWidget(new QLabel(trText(QStringLiteral("保留份数")), opsCard));
    cleanRow->addWidget(cleanupRetainSpin_);
    form->addRow(QStringLiteral("dataDir"), cleanRow);
    oLayout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *probeBtn = makeBtn(trText(QStringLiteral("预览 4LW 探针脚本")), opsCard,
                             QStringLiteral("zkOpsPreviewProbeBtn"), true);
    auto *cliBtn = makeBtn(trText(QStringLiteral("预览 zkCli 脚本")), opsCard,
                           QStringLiteral("zkOpsPreviewCliBtn"));
    auto *cleanBtn = makeBtn(trText(QStringLiteral("预览清理脚本")), opsCard,
                             QStringLiteral("zkOpsPreviewCleanupBtn"));
    connect(probeBtn, &PushButton::clicked, this, [this] { previewFourLetterProbeScript(); });
    connect(cliBtn, &PushButton::clicked, this, [this] { previewZkCliScript(); });
    connect(cleanBtn, &PushButton::clicked, this, [this] { previewCleanupScript(); });
    btnRow->addWidget(probeBtn);
    btnRow->addWidget(cliBtn);
    btnRow->addWidget(cleanBtn);
    oLayout->addLayout(btnRow);
    pageLayout->addWidget(opsCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ZooKeeperToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("zkToolsConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *ZooKeeperToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("zkToolsStatusLabel"));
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

void ZooKeeperToolsDialog::refreshThemeStyles() {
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

void ZooKeeperToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int ZooKeeperToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString ZooKeeperToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void ZooKeeperToolsDialog::setSnapshotInputs(const QString &rootPath,
                                             const QString &leftJson,
                                             const QString &rightJson) {
    if (snapRootInput_)
        snapRootInput_->setText(normalizeZkPath(rootPath));
    if (snapLeftEdit_)
        snapLeftEdit_->setPlainText(leftJson);
    if (snapRightEdit_)
        snapRightEdit_->setPlainText(rightJson);
}

void ZooKeeperToolsDialog::setAclInputs(const QString &path,
                                        const QString &scheme,
                                        const QString &id,
                                        int perms,
                                        bool recursive) {
    if (aclPathInput_)
        aclPathInput_->setText(normalizeZkPath(path));
    if (aclSchemeSelect_) {
        const int idx = aclSchemeSelect_->findData(scheme);
        if (idx >= 0)
            aclSchemeSelect_->setCurrentIndex(idx);
    }
    if (aclIdInput_)
        aclIdInput_->setText(id);
    if (aclCreateCheck_)
        aclCreateCheck_->setChecked((perms & ZkPermCreate) != 0);
    if (aclDeleteCheck_)
        aclDeleteCheck_->setChecked((perms & ZkPermDelete) != 0);
    if (aclReadCheck_)
        aclReadCheck_->setChecked((perms & ZkPermRead) != 0);
    if (aclWriteCheck_)
        aclWriteCheck_->setChecked((perms & ZkPermWrite) != 0);
    if (aclAdminCheck_)
        aclAdminCheck_->setChecked((perms & ZkPermAdmin) != 0);
    if (aclRecursiveCheck_)
        aclRecursiveCheck_->setChecked(recursive);
    aclEntries_.clear();
    ZkAclEntry entry{scheme, scheme == QLatin1String("auth") ? QString{} : id, perms};
    if (validateZkAclEntry(entry))
        aclEntries_.append(entry);
    refreshAclTable();
}

void ZooKeeperToolsDialog::setMntrText(const QString &mntrText, const QString &word) {
    if (flwWordSelect_) {
        const int idx = flwWordSelect_->findData(word.trimmed().toLower());
        if (idx >= 0)
            flwWordSelect_->setCurrentIndex(idx);
    }
    if (flwInputEdit_)
        flwInputEdit_->setPlainText(mntrText);
}

QString ZooKeeperToolsDialog::effectivePath(TextInput *input) const {
    const QString raw = input ? input->text() : initialPath_;
    return normalizeZkPath(raw);
}

void ZooKeeperToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void ZooKeeperToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void ZooKeeperToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void ZooKeeperToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const btns[] = {
        refreshStatusBtn_, snapExportLiveBtn_, lockScanLiveBtn_, aclLoadLiveBtn_
    };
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

void ZooKeeperToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void ZooKeeperToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<ZooKeeperToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<ZooKeeperToolsDialog> self(this);
    setBusy(true, taskLabel);
    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (!self.isNull())
                        self->finishWorkerWithError(
                            trText(QStringLiteral("任务异常：%1")).arg(err));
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

void ZooKeeperToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

QString ZooKeeperToolsDialog::previewSnapshotCommand() {
    try {
        const QString path = effectivePath(snapRootInput_);
        const QString out = QStringLiteral("%1\n%2\n%3\n%4")
                                .arg(buildZkReadCommandJson(QStringLiteral("stat"), path),
                                     buildZkReadCommandJson(QStringLiteral("get"), path),
                                     buildZkReadCommandJson(QStringLiteral("acl"), path),
                                     buildZkReadCommandJson(QStringLiteral("children"), path));
        appendConsole(QStringLiteral("// ZNode snapshot commands\n%1").arg(out));
        setStatusMessage(trText(QStringLiteral("已生成子树采样命令预览")));
        return out;
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return {};
    }
}

QString ZooKeeperToolsDialog::previewSnapshotDiff() {
    onCompareSnapshots();
    return diffSummaryLabel_ ? diffSummaryLabel_->text() : QString{};
}

QString ZooKeeperToolsDialog::previewLockScanCommand() {
    try {
        const QString path = effectivePath(lockRootInput_);
        const QString out = QStringLiteral("%1\n%2")
                                .arg(buildZkReadCommandJson(QStringLiteral("children"), path),
                                     buildZkReadCommandJson(QStringLiteral("stat"), path));
        appendConsole(QStringLiteral("// Ephemeral & lock scan\n%1").arg(out));
        setStatusMessage(trText(QStringLiteral("已生成临时节点与锁扫描命令预览")));
        return out;
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return {};
    }
}

QString ZooKeeperToolsDialog::previewSetAclScript() {
    try {
        const QString script = buildZkSetAclCliScript(
            profile_.host,
            profile_.port,
            effectivePath(aclPathInput_),
            aclEntries_,
            aclVersionSpin_ ? aclVersionSpin_->value() : -1,
            aclRecursiveCheck_ && aclRecursiveCheck_->isChecked());
        appendConsole(QStringLiteral("// setAcl script (redacted)\n%1").arg(script));
        setStatusMessage(trText(QStringLiteral("已生成脱敏 setAcl 脚本预览")));
        return script;
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return {};
    }
}

QString ZooKeeperToolsDialog::previewSetAclCommandJson() {
    try {
        const int version = aclVersionSpin_ ? std::max(0, aclVersionSpin_->value()) : 0;
        const QString path = effectivePath(aclPathInput_);
        const QString json = buildZkSetAclCommandJson(path, aclEntries_, version, path);
        appendConsole(QStringLiteral("// setAcl JSON\n%1").arg(json));
        setStatusMessage(trText(QStringLiteral("已生成在线 setAcl JSON 命令预览")));
        return json;
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return {};
    }
}

QString ZooKeeperToolsDialog::previewFourLetterProbeScript() {
    try {
        const QString script = buildZkFourLetterProbeScript(
            opsHostInput_ ? opsHostInput_->text() : profile_.host,
            opsPortSpin_ ? opsPortSpin_->value() : profile_.port);
        appendConsole(QStringLiteral("// 4LW probe script\n%1").arg(script));
        setStatusMessage(trText(QStringLiteral("已生成四字命令探针脚本预览")));
        return script;
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return {};
    }
}

QString ZooKeeperToolsDialog::previewZkCliScript() {
    try {
        const QString script = buildZkCliConnectScript(
            opsHostInput_ ? opsHostInput_->text() : profile_.host,
            opsPortSpin_ ? opsPortSpin_->value() : profile_.port,
            opsChrootInput_ ? opsChrootInput_->text() : initialPath_,
            opsDigestAuthCheck_ && opsDigestAuthCheck_->isChecked());
        appendConsole(QStringLiteral("// zkCli.sh script (redacted)\n%1").arg(script));
        setStatusMessage(trText(QStringLiteral("已生成脱敏 zkCli 连接脚本预览")));
        return script;
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return {};
    }
}

QString ZooKeeperToolsDialog::previewCleanupScript() {
    try {
        const QString script = buildZkCleanupScript(
            cleanupDataDirInput_ ? cleanupDataDirInput_->text() : QStringLiteral("/var/lib/zookeeper/data"),
            cleanupLogDirInput_ ? cleanupLogDirInput_->text() : QString{},
            cleanupRetainSpin_ ? cleanupRetainSpin_->value() : 5);
        appendConsole(QStringLiteral("// zkCleanup.sh script\n%1").arg(script));
        setStatusMessage(trText(QStringLiteral("已生成快照与事务日志清理脚本预览")));
        return script;
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return {};
    }
}

QString ZooKeeperToolsDialog::previewMntrDiagnosis() {
    onParseFourLetter();
    return healthSummaryLabel_ ? healthSummaryLabel_->text() : QString{};
}

void ZooKeeperToolsDialog::onRefreshStatus() {
    const ConnectionProfile prof = profile_;
    const QString path = initialPath_;
    const QString cmd = buildZkReadCommandJson(QStringLiteral("service"), path);
    appendConsole(QStringLiteral("// service\n%1").arg(cmd));
    startWorker(trText(QStringLiteral("正在检查 ZooKeeper 会话状态")),
                [prof, cmd](const Cancellation &cancel, QPointer<ZooKeeperToolsDialog> self) {
        const QueryResult res = executeZkCommand(prof, cmd, cancel);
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
                self->setStatusMessage(trText(QStringLiteral("ZooKeeper 会话检查成功")));
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void ZooKeeperToolsDialog::onExportLiveSnapshot() {
    const ConnectionProfile prof = profile_;
    const QString root = effectivePath(snapRootInput_);
    const int maxNodes = snapMaxNodesSpin_ ? snapMaxNodesSpin_->value() : 250;
    const int maxDepth = snapMaxDepthSpin_ ? snapMaxDepthSpin_->value() : 6;
    startWorker(trText(QStringLiteral("正在导出实时 ZNode 子树")),
                [prof, root, maxNodes, maxDepth](const Cancellation &cancel,
                                                 QPointer<ZooKeeperToolsDialog> self) {
        QString err;
        const ZkSubtreeSnapshot snap = collectZkSubtreeSnapshot(
            prof, root, maxNodes, maxDepth, cancel, &err);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, snap, err] {
            if (self.isNull())
                return;
            if (!err.isEmpty()) {
                self->finishWorkerWithError(err);
                return;
            }
            self->lastLiveSnapshot_ = snap;
            if (self->snapLeftEdit_)
                self->snapLeftEdit_->setPlainText(exportZkSubtreeJson(snap, true));
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setStatusMessage(trText(QStringLiteral("已导出 %1 个 ZNode 快照"))
                                       .arg(int(snap.nodes.size())));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void ZooKeeperToolsDialog::onExportSnapshotToFile() {
    const QString text = snapLeftEdit_ ? snapLeftEdit_->toPlainText() : QString{};
    if (text.trimmed().isEmpty()) {
        setStatusMessage(trText(QStringLiteral("请先导出或粘贴基线快照 JSON")), QStringLiteral("warning"));
        return;
    }
    const QString filePath = QFileDialog::getSaveFileName(
        this, trText(QStringLiteral("保存 ZNode 快照")), QStringLiteral("zk_snapshot.json"),
        QStringLiteral("JSON (*.json)"));
    if (filePath.isEmpty())
        return;
    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setStatusMessage(trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()),
                         QStringLiteral("danger"));
        return;
    }
    file.write(text.toUtf8());
    setStatusMessage(trText(QStringLiteral("已保存快照至 %1")).arg(filePath));
}

void ZooKeeperToolsDialog::onImportJsonInto(MultiLineInput *target, const QString &title) {
    if (!target)
        return;
    const QString filePath = QFileDialog::getOpenFileName(
        this, title, QString{}, QStringLiteral("JSON (*.json);;All Files (*)"));
    if (filePath.isEmpty())
        return;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        setStatusMessage(trText(QStringLiteral("无法读取文件：%1")).arg(file.errorString()),
                         QStringLiteral("danger"));
        return;
    }
    target->setPlainText(QString::fromUtf8(file.read(8 * 1024 * 1024)));
    setStatusMessage(trText(QStringLiteral("已加载 %1")).arg(filePath));
}

void ZooKeeperToolsDialog::onCompareSnapshots() {
    QString errLeft, errRight;
    const ZkSubtreeSnapshot left = parseZkSubtreeJson(
        snapLeftEdit_ ? snapLeftEdit_->toPlainText() : QString{}, &errLeft);
    if (!errLeft.isEmpty()) {
        setStatusMessage(trText(QStringLiteral("基线快照错误：%1")).arg(errLeft),
                         QStringLiteral("danger"));
        return;
    }
    const ZkSubtreeSnapshot right = parseZkSubtreeJson(
        snapRightEdit_ ? snapRightEdit_->toPlainText() : QString{}, &errRight);
    if (!errRight.isEmpty()) {
        setStatusMessage(trText(QStringLiteral("目标快照错误：%1")).arg(errRight),
                         QStringLiteral("danger"));
        return;
    }
    const ZkSubtreeDiffResult diff = diffZkSubtrees(left, right);
    const QString summary = trText(QStringLiteral("新增：%1  ·  删除：%2  ·  修改：%3"))
                                .arg(diff.addedCount).arg(diff.removedCount).arg(diff.modifiedCount);
    if (diffSummaryLabel_)
        diffSummaryLabel_->setText(summary);
    diffTable_->setRowCount(int(diff.entries.size()));
    for (int r = 0; r < int(diff.entries.size()); ++r) {
        const auto &e = diff.entries.at(r);
        setRowValues(diffTable_, r, QStringList{
            diffKindText(e.kind), e.path, e.summary,
            previewBytesInline(e.oldData, e.oldNullData),
            previewBytesInline(e.newData, e.newNullData)
        });
    }
    appendConsole(QStringLiteral("// ZNode diff\n%1").arg(summary));
    setStatusMessage(summary);
}

void ZooKeeperToolsDialog::onScanLiveLocks() {
    const ConnectionProfile prof = profile_;
    const QString root = effectivePath(lockRootInput_);
    const int maxNodes = lockMaxNodesSpin_ ? lockMaxNodesSpin_->value() : 300;
    startWorker(trText(QStringLiteral("正在扫描临时节点与锁队列")),
                [prof, root, maxNodes](const Cancellation &cancel,
                                       QPointer<ZooKeeperToolsDialog> self) {
        QString err;
        const ZkSubtreeSnapshot snap = collectZkSubtreeSnapshot(
            prof, root, maxNodes, 8, cancel, &err);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, snap, err] {
            if (self.isNull())
                return;
            if (!err.isEmpty()) {
                self->finishWorkerWithError(err);
                return;
            }
            self->lastLiveSnapshot_ = snap;
            self->populateLockReport(analyzeZkEphemeralAndLocks(snap.nodes));
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void ZooKeeperToolsDialog::onAnalyzeLocksFromSnapshot() {
    QString err;
    const QString text = snapLeftEdit_ ? snapLeftEdit_->toPlainText() : QString{};
    const ZkSubtreeSnapshot snap = text.trimmed().isEmpty()
        ? lastLiveSnapshot_
        : parseZkSubtreeJson(text, &err);
    if (!err.isEmpty()) {
        setStatusMessage(err, QStringLiteral("danger"));
        return;
    }
    populateLockReport(analyzeZkEphemeralAndLocks(snap.nodes));
}

void ZooKeeperToolsDialog::populateLockReport(const ZkEphemeralLockReport &report) {
    const QString summary = trText(QStringLiteral("扫描节点：%1  ·  临时节点：%2  ·  活跃会话：%3  ·  锁队列：%4"))
                                .arg(report.totalScanned)
                                .arg(report.ephemeralCount)
                                .arg(report.distinctSessionCount)
                                .arg(report.lockQueueCount);
    if (lockSummaryLabel_)
        lockSummaryLabel_->setText(summary);
    lockQueuesTable_->setRowCount(int(report.lockQueues.size()));
    for (int r = 0; r < int(report.lockQueues.size()); ++r) {
        const auto &q = report.lockQueues.at(r);
        setRowValues(lockQueuesTable_, r, QStringList{
            q.parentPath, q.lockPrefix, q.holderPath, q.holderSessionHex,
            QString::number(q.totalParticipants), QString::number(q.waiterCount)
        });
    }
    ephemeralTable_->setRowCount(int(report.ephemeralNodes.size()));
    for (int r = 0; r < int(report.ephemeralNodes.size()); ++r) {
        const auto &e = report.ephemeralNodes.at(r);
        setRowValues(ephemeralTable_, r, QStringList{
            e.path, e.sessionHex,
            e.isSequential ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")),
            e.isSequential ? QString::number(e.sequenceNumber) : QStringLiteral("-"),
            QString::number(e.dataLength), e.previewData
        });
    }
    setStatusMessage(summary);
}

void ZooKeeperToolsDialog::onReadLiveAcl() {
    const ConnectionProfile prof = profile_;
    const QString cmd = buildZkReadCommandJson(QStringLiteral("acl"), effectivePath(aclPathInput_));
    appendConsole(QStringLiteral("// acl\n%1").arg(cmd));
    startWorker(trText(QStringLiteral("正在读取节点 ACL")),
                [prof, cmd](const Cancellation &cancel, QPointer<ZooKeeperToolsDialog> self) {
        const QueryResult res = executeZkCommand(prof, cmd, cancel);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res] {
            if (self.isNull())
                return;
            if (!res.error.isEmpty()) {
                self->finishWorkerWithError(res.error);
                return;
            }
            self->aclEntries_.clear();
            int aversion = -1;
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const auto &row = res.rows.at(r);
                if (int(row.size()) < 3)
                    continue;
                self->aclEntries_.append(
                    ZkAclEntry{row.at(0).toString(), row.at(1).toString(), row.at(2).toInt()});
                if (int(row.size()) >= 4 && aversion < 0)
                    aversion = row.at(3).toInt();
            }
            if (aversion >= 0 && self->aclVersionSpin_)
                self->aclVersionSpin_->setValue(aversion);
            self->refreshAclTable();
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setStatusMessage(trText(QStringLiteral("已读取 %1 项 ACL 条目"))
                                       .arg(int(self->aclEntries_.size())));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void ZooKeeperToolsDialog::onAddAclEntry() {
    const QString scheme = aclSchemeSelect_ ? aclSchemeSelect_->currentData().toString() : QString{};
    const QString id = aclIdInput_ ? aclIdInput_->text().trimmed() : QString{};
    const int perms = encodeZkAclPerms(
        aclCreateCheck_ && aclCreateCheck_->isChecked(),
        aclDeleteCheck_ && aclDeleteCheck_->isChecked(),
        aclReadCheck_ && aclReadCheck_->isChecked(),
        aclWriteCheck_ && aclWriteCheck_->isChecked(),
        aclAdminCheck_ && aclAdminCheck_->isChecked());
    const ZkAclEntry entry{scheme, scheme == QLatin1String("auth") ? QString{} : id, perms};
    QString err;
    if (!validateZkAclEntry(entry, &err)) {
        setStatusMessage(err, QStringLiteral("danger"));
        return;
    }
    aclEntries_.append(entry);
    refreshAclTable();
    setStatusMessage(trText(QStringLiteral("已添加 ACL 条目：%1")).arg(describeZkAclEntry(entry)));
}

void ZooKeeperToolsDialog::onRemoveSelectedAclEntry() {
    const int row = aclTable_ ? aclTable_->currentRow() : -1;
    if (row >= 0 && row < int(aclEntries_.size())) {
        aclEntries_.removeAt(row);
        refreshAclTable();
    }
}

void ZooKeeperToolsDialog::refreshAclTable() {
    if (!aclTable_)
        return;
    aclTable_->setRowCount(int(aclEntries_.size()));
    for (int r = 0; r < int(aclEntries_.size()); ++r) {
        const auto &e = aclEntries_.at(r);
        setRowValues(aclTable_, r, QStringList{
            e.scheme, e.id, formatZkAclPermString(e.perms),
            QString::number(e.perms), describeZkAclEntry(e)
        });
    }
}

void ZooKeeperToolsDialog::onParseFourLetter() {
    const QString word = flwWordSelect_
        ? flwWordSelect_->currentData().toString() : QStringLiteral("mntr");
    const QString raw = flwInputEdit_ ? flwInputEdit_->toPlainText() : QString{};
    if (word == QLatin1String("mntr")) {
        const ZkMntrMetrics metrics = parseZkMntr(raw);
        const ZkClusterHealthReport report = analyzeZkClusterHealth(metrics);
        if (healthSummaryLabel_)
            healthSummaryLabel_->setText(report.summary);
        if (healthBadge_) {
            healthBadge_->setText(severityText(report.overallSeverity));
            healthBadge_->setProperty("badgeKind", severityBadgeKind(report.overallSeverity));
            if (auto *st = healthBadge_->style()) {
                st->unpolish(healthBadge_);
                st->polish(healthBadge_);
            }
        }
        healthAlertsTable_->setRowCount(int(report.alerts.size()));
        for (int r = 0; r < int(report.alerts.size()); ++r) {
            const auto &a = report.alerts.at(r);
            setRowValues(healthAlertsTable_, r, QStringList{
                severityText(a.severity), a.code, a.message
            });
        }
        appendConsole(QStringLiteral("// mntr diagnosis\n%1").arg(report.summary));
        setStatusMessage(report.summary);
        return;
    }

    const ZkFourLetterSummary summary = parseZkFourLetterOutput(word, raw);
    if (healthSummaryLabel_)
        healthSummaryLabel_->setText(summary.headline);
    if (healthBadge_) {
        healthBadge_->setText(summary.ok ? trText(QStringLiteral("正常"))
                                         : trText(QStringLiteral("异常")));
        healthBadge_->setProperty("badgeKind", summary.ok ? QStringLiteral("success")
                                                          : QStringLiteral("warning"));
        if (auto *st = healthBadge_->style()) {
            st->unpolish(healthBadge_);
            st->polish(healthBadge_);
        }
    }
    healthAlertsTable_->setRowCount(int(summary.entries.size()));
    int r = 0;
    for (auto it = summary.entries.constBegin(); it != summary.entries.constEnd(); ++it, ++r) {
        setRowValues(healthAlertsTable_, r, QStringList{word, it.key(), it.value()});
    }
    appendConsole(QStringLiteral("// %1\n%2").arg(word, summary.headline));
    setStatusMessage(summary.headline);
}

} // namespace quesail::ui
