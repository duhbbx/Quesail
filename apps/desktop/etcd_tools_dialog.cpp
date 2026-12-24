// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "etcd_tools_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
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

QString formatBytes(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0) return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0) return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    return QStringLiteral("%1 GB").arg(QString::number(mb / 1024.0, 'f', 2));
}

QLabel *makeSectionTitle(const QString &text, QWidget *parent, int deltaPx = 1) {
    auto *label = new QLabel(text, parent);
    applyRelativeFont(label, deltaPx, true);
    return label;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    if (!title.isEmpty()) layout->addWidget(makeSectionTitle(title, card));
    return layout;
}

PushButton *makeBtn(const QString &text, QWidget *parent, const QString &objName = {}, bool primary = false) {
    auto *btn = new PushButton(text, parent);
    if (!objName.isEmpty()) btn->setObjectName(objName);
    if (primary) btn->setProperty("primary", true);
    return btn;
}

NumberInput *makeSpin(int minVal, int maxVal, int val, QWidget *parent,
                      const QString &suffix = {}, const QString &objName = {}) {
    auto *spin = new NumberInput(parent);
    if (!objName.isEmpty()) spin->setObjectName(objName);
    spin->setRange(minVal, maxVal);
    spin->setValue(val);
    if (!suffix.isEmpty()) spin->setSuffix(suffix);
    return spin;
}

TextInput *makeField(const QString &placeholder, QWidget *parent,
                     const QString &text = {}, const QString &objName = {}) {
    auto *edit = new TextInput(parent);
    if (!objName.isEmpty()) edit->setObjectName(objName);
    if (!placeholder.isEmpty()) edit->setPlaceholderText(placeholder);
    if (!text.isEmpty()) edit->setText(text);
    return edit;
}

MultiLineInput *makeMonoEdit(const QString &placeholder, QWidget *parent, int minHeight, const QString &objName = {}) {
    auto *edit = new MultiLineInput(parent);
    if (!objName.isEmpty()) edit->setObjectName(objName);
    edit->setPlaceholderText(placeholder);
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    edit->setMinimumHeight(minHeight);
    return edit;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        auto *item = new QTableWidgetItem(values.at(c));
        item->setTextAlignment(c < int(aligns.size()) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter));
        table->setItem(row, c, item);
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString prefix = profile.database.trimmed().isEmpty() ? QStringLiteral("/") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? trText(QStringLiteral("匿名")) : profile.user.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4  ·  %5").arg(name, host).arg(profile.port > 0 ? profile.port : 2379).arg(prefix, user);
}

QString formatResultSummary(const QueryResult &res) {
    if (res.cancelled) return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty()) return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（返回行数：%1，耗时：%2 ms）")).arg(int(res.rows.size())).arg(res.elapsedMs);
}

QString diffKindLabel(EtcdDiffEntry::Kind kind) {
    switch (kind) {
    case EtcdDiffEntry::Kind::Added: return trText(QStringLiteral("新增"));
    case EtcdDiffEntry::Kind::Removed: return trText(QStringLiteral("删除"));
    case EtcdDiffEntry::Kind::Modified: return trText(QStringLiteral("变更"));
    }
    return {};
}

} // namespace

EtcdToolsDialog::EtcdToolsDialog(const ConnectionProfile &profile, QWidget *parent,
                                 int initialTab, const QString &initialPrefix)
    : Dialog(parent), profile_(profile),
      initialPrefix_(initialPrefix.isEmpty() ? profile.database : initialPrefix) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("etcdDbaDialog"));
    setWindowTitle(trText(QStringLiteral("Etcd 日常与集群运维工具箱")));
    resize(1040, 720);
    setMinimumSize(880, 600);
    buildUi(initialTab);
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

EtcdToolsDialog::~EtcdToolsDialog() {
    if (activeCancel_) activeCancel_->store(true);
}

void EtcdToolsDialog::buildUi(int initialTab) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);
    root->addWidget(buildHeaderCard());

    if (etcdDbaIsV2(profile_)) {
        auto *noticeCard = makeCard(this);
        auto *nl = new QHBoxLayout(noticeCard);
        nl->setContentsMargins(14, 8, 14, 8);
        v2NoticeLabel_ = new QLabel(
            trText(QStringLiteral("提示：当前连接使用 etcd v2 API，不支持 MVCC 历史 Revision、Lease 租约、Compact/Defrag 与 v3 Snapshot，相关脚本已自动切换为 v2 等效说明。")),
            noticeCard);
        v2NoticeLabel_->setObjectName(QStringLiteral("etcdDbaV2Notice"));
        v2NoticeLabel_->setWordWrap(true);
        nl->addWidget(v2NoticeLabel_, 1);
        root->addWidget(noticeCard);
    }

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);
    auto *topPane = new QWidget(splitter);
    auto *topLayout = new QHBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(10);

    sidebar_ = new CategoryList(topPane);
    sidebar_->setObjectName(QStringLiteral("etcdDbaSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("键值快照与 Diff")),
        trText(QStringLiteral("租约与 Watch")),
        trText(QStringLiteral("集群与 Raft 诊断")),
        trText(QStringLiteral("压缩、告警与备份"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("etcdDbaPages"));
    pages_->addWidget(buildSnapshotDiffPage());
    pages_->addWidget(buildLeaseWatchPage());
    pages_->addWidget(buildClusterPage());
    pages_->addWidget(buildMaintenancePage());
    topLayout->addWidget(pages_, 1);
    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);

    const int safeTab = (initialTab >= 0 && initialTab < pages_->count()) ? initialTab : 0;
    sidebar_->setCurrentRow(safeTab);
    pages_->setCurrentIndex(safeTab);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{500, 150});
    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *EtcdToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *EtcdToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *EtcdToolsDialog::makeStyledTable(const QStringList &headers, const QVector<int> &widths,
                                               const QString &objectName, QWidget *parent) {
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
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i)
        if (widths.at(i) > 0) table->setColumnWidth(i, widths.at(i));
    return table;
}

QWidget *EtcdToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("Etcd 日常与集群运维工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(etcdDbaIsV2(profile_) ? QStringLiteral("etcd v2") : QStringLiteral("etcd v3"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("etcdDbaEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("etcdDbaStatusBadge"));
    refreshStatusBtn_ = makeBtn(trText(QStringLiteral("刷新状态")), card, QStringLiteral("etcdDbaRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *EtcdToolsDialog::buildSnapshotDiffPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *scanCard = makeCard(container);
    auto *sLayout = makeCardLayout(scanCard, trText(QStringLiteral("前缀扫描与快照导出")));
    auto *sRow = new QHBoxLayout();
    sRow->setSpacing(8);
    scanPrefixInput_ = makeField(trText(QStringLiteral("键前缀（例如 /app/config/）")), scanCard,
                                 initialPrefix_.isEmpty() ? QStringLiteral("/") : initialPrefix_, QStringLiteral("etcdDbaScanPrefixInput"));
    scanKeysOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅键名")), scanCard);
    scanRevisionSpin_ = makeSpin(0, 2000000000, 0, scanCard, {}, QStringLiteral("etcdDbaScanRevisionSpin"));
    sRow->addWidget(new QLabel(trText(QStringLiteral("前缀")), scanCard));
    sRow->addWidget(scanPrefixInput_, 1);
    sRow->addWidget(new QLabel(QStringLiteral("Revision"), scanCard));
    sRow->addWidget(scanRevisionSpin_);
    sRow->addWidget(scanKeysOnlyCheck_);
    sLayout->addLayout(sRow);

    auto *sBtns = new QHBoxLayout();
    sBtns->setSpacing(8);
    auto *prevScanBtn = makeBtn(trText(QStringLiteral("预览扫描命令")), scanCard, QStringLiteral("etcdDbaPreviewScanCmdBtn"));
    auto *prevScanCliBtn = makeBtn(trText(QStringLiteral("预览 etcdctl")), scanCard, QStringLiteral("etcdDbaPreviewScanCliBtn"));
    scanRunBtn_ = makeBtn(trText(QStringLiteral("执行扫描")), scanCard, QStringLiteral("etcdDbaRunScanBtn"), true);
    auto *exportJsonBtn = makeBtn(trText(QStringLiteral("导出 JSON 快照")), scanCard, QStringLiteral("etcdDbaExportJsonBtn"));
    auto *exportYamlBtn = makeBtn(trText(QStringLiteral("导出 YAML 快照")), scanCard, QStringLiteral("etcdDbaExportYamlBtn"));
    connect(prevScanBtn, &PushButton::clicked, this, [this] { previewScanCommand(); });
    connect(prevScanCliBtn, &PushButton::clicked, this, [this] { previewScanCli(); });
    connect(scanRunBtn_, &PushButton::clicked, this, [this] { onRunScan(); });
    connect(exportJsonBtn, &PushButton::clicked, this, [this] { onExportJsonSnapshot(); });
    connect(exportYamlBtn, &PushButton::clicked, this, [this] { onExportYamlSnapshot(); });
    sBtns->addWidget(prevScanBtn); sBtns->addWidget(prevScanCliBtn); sBtns->addWidget(scanRunBtn_);
    sBtns->addStretch(1); sBtns->addWidget(exportJsonBtn); sBtns->addWidget(exportYamlBtn);
    sLayout->addLayout(sBtns);
    scanTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("键")), trText(QStringLiteral("值")), trText(QStringLiteral("修改 Rev")),
                    trText(QStringLiteral("创建 Rev")), trText(QStringLiteral("租约"))},
        QVector<int>{240, 260, 90, 90, 90}, QStringLiteral("etcdDbaScanTable"), scanCard);
    scanTable_->setMinimumHeight(140);
    sLayout->addWidget(scanTable_);
    pageLayout->addWidget(scanCard);

    auto *histCard = makeCard(container);
    auto *hLayout = makeCardLayout(histCard, trText(QStringLiteral("历史 Revision 回溯与回滚")));
    auto *hGrid = new QGridLayout();
    hGrid->setSpacing(8);
    historyKeyInput_ = makeField(trText(QStringLiteral("目标键名（例如 /app/config/timeout）")), histCard, QStringLiteral("/app/config/key"));
    historyStartRevSpin_ = makeSpin(1, 2000000000, 1, histCard);
    historyEndRevSpin_ = makeSpin(0, 2000000000, 0, histCard);
    rollbackValueInput_ = makeField(trText(QStringLiteral("待回滚写入的值（可选，用于离线直写或事务预览）")), histCard);
    rollbackCurrentRevSpin_ = makeSpin(1, 2000000000, 1, histCard);
    hGrid->addWidget(new QLabel(trText(QStringLiteral("键名")), histCard), 0, 0);
    hGrid->addWidget(historyKeyInput_, 0, 1, 1, 3);
    hGrid->addWidget(new QLabel(trText(QStringLiteral("起始 Rev")), histCard), 1, 0);
    hGrid->addWidget(historyStartRevSpin_, 1, 1);
    hGrid->addWidget(new QLabel(trText(QStringLiteral("结束 Rev")), histCard), 1, 2);
    hGrid->addWidget(historyEndRevSpin_, 1, 3);
    hGrid->addWidget(new QLabel(trText(QStringLiteral("目标值")), histCard), 2, 0);
    hGrid->addWidget(rollbackValueInput_, 2, 1);
    hGrid->addWidget(new QLabel(trText(QStringLiteral("当前 ModRev")), histCard), 2, 2);
    hGrid->addWidget(rollbackCurrentRevSpin_, 2, 3);
    hLayout->addLayout(hGrid);

    auto *hBtns = new QHBoxLayout();
    hBtns->setSpacing(8);
    auto *prevHistBtn = makeBtn(trText(QStringLiteral("预览历史脚本")), histCard, QStringLiteral("etcdDbaPreviewHistoryBtn"));
    historyLoadBtn_ = makeBtn(trText(QStringLiteral("读取历史值")), histCard);
    auto *prevRollbackBtn = makeBtn(trText(QStringLiteral("预览回滚脚本")), histCard, QStringLiteral("etcdDbaPreviewRollbackBtn"));
    auto *prevRollbackCmdBtn = makeBtn(trText(QStringLiteral("预览回滚事务")), histCard);
    connect(prevHistBtn, &PushButton::clicked, this, [this] { previewHistoryScript(); });
    connect(historyLoadBtn_, &PushButton::clicked, this, [this] { onLoadRevisionValue(); });
    connect(prevRollbackBtn, &PushButton::clicked, this, [this] { previewRollbackScript(); });
    connect(prevRollbackCmdBtn, &PushButton::clicked, this, [this] { previewRollbackCommand(); });
    hBtns->addWidget(prevHistBtn); hBtns->addWidget(historyLoadBtn_);
    hBtns->addWidget(prevRollbackBtn); hBtns->addWidget(prevRollbackCmdBtn); hBtns->addStretch(1);
    hLayout->addLayout(hBtns);
    pageLayout->addWidget(histCard);

    auto *diffCard = makeCard(container);
    auto *dLayout = makeCardLayout(diffCard, trText(QStringLiteral("前缀与快照 Diff 对比")));
    auto *dEditors = new QHBoxLayout();
    dEditors->setSpacing(8);
    auto *baseCol = new QVBoxLayout();
    baseCol->addWidget(new QLabel(trText(QStringLiteral("基线快照 JSON")), diffCard));
    diffBaselineEdit_ = makeMonoEdit(trText(QStringLiteral("粘贴基线快照 JSON 或载入当前扫描结果")), diffCard, 96, QStringLiteral("etcdDbaDiffBaselineEdit"));
    baseCol->addWidget(diffBaselineEdit_);
    auto *targetCol = new QVBoxLayout();
    targetCol->addWidget(new QLabel(trText(QStringLiteral("目标快照 JSON")), diffCard));
    diffTargetEdit_ = makeMonoEdit(trText(QStringLiteral("粘贴目标快照 JSON 或载入当前扫描结果")), diffCard, 96, QStringLiteral("etcdDbaDiffTargetEdit"));
    targetCol->addWidget(diffTargetEdit_);
    dEditors->addLayout(baseCol, 1); dEditors->addLayout(targetCol, 1);
    dLayout->addLayout(dEditors);

    auto *dBtns = new QHBoxLayout();
    dBtns->setSpacing(8);
    auto *loadBaseBtn = makeBtn(trText(QStringLiteral("载入当前为基线")), diffCard);
    auto *loadTargetBtn = makeBtn(trText(QStringLiteral("载入当前为目标")), diffCard);
    auto *runDiffBtn = makeBtn(trText(QStringLiteral("执行 Diff 对比")), diffCard, QStringLiteral("etcdDbaRunDiffBtn"), true);
    diffSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未执行对比")), diffCard);
    diffSummaryLabel_->setObjectName(QStringLiteral("etcdDbaDiffSummaryLabel"));
    diffSummaryLabel_->setProperty("muted", true);
    connect(loadBaseBtn, &PushButton::clicked, this, [this] { onLoadCurrentAsBaseline(); });
    connect(loadTargetBtn, &PushButton::clicked, this, [this] { onLoadCurrentAsTarget(); });
    connect(runDiffBtn, &PushButton::clicked, this, [this] { runSnapshotDiffNow(); });
    dBtns->addWidget(loadBaseBtn); dBtns->addWidget(loadTargetBtn); dBtns->addWidget(runDiffBtn); dBtns->addWidget(diffSummaryLabel_, 1);
    dLayout->addLayout(dBtns);
    diffTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("类型")), trText(QStringLiteral("键")), trText(QStringLiteral("基线 Rev")),
                    trText(QStringLiteral("目标 Rev")), trText(QStringLiteral("基线值")), trText(QStringLiteral("目标值"))},
        QVector<int>{64, 220, 80, 80, 160, 160}, QStringLiteral("etcdDbaDiffTable"), diffCard);
    diffTable_->setMinimumHeight(130);
    dLayout->addWidget(diffTable_);
    pageLayout->addWidget(diffCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *EtcdToolsDialog::buildLeaseWatchPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *leaseCard = makeCard(container);
    auto *lLayout = makeCardLayout(leaseCard, trText(QStringLiteral("Lease 租约与 TTL 管理")));
    auto *lGrid = new QGridLayout();
    lGrid->setSpacing(8);
    leaseIdInput_ = makeField(trText(QStringLiteral("Lease ID（十进制或 16 进制）")), leaseCard, QStringLiteral("1001"), QStringLiteral("etcdDbaLeaseIdInput"));
    leaseTtlSpin_ = makeSpin(1, 31536000, 60, leaseCard, QStringLiteral(" s"), QStringLiteral("etcdDbaLeaseTtlSpin"));
    leaseKeyInput_ = makeField(trText(QStringLiteral("绑定键名")), leaseCard, QStringLiteral("/service/instance-1"), QStringLiteral("etcdDbaLeaseKeyInput"));
    leaseValueInput_ = makeField(trText(QStringLiteral("键值内容")), leaseCard, QStringLiteral("alive"), QStringLiteral("etcdDbaLeaseValueInput"));
    leaseOnceCheck_ = new CheckBox(trText(QStringLiteral("keep-alive 单次续期 (--once)")), leaseCard);
    leaseListKeysCheck_ = new CheckBox(trText(QStringLiteral("TTL 查询附带关联键 (--keys)")), leaseCard);
    leaseListKeysCheck_->setChecked(true);
    lGrid->addWidget(new QLabel(QStringLiteral("Lease ID"), leaseCard), 0, 0); lGrid->addWidget(leaseIdInput_, 0, 1);
    lGrid->addWidget(new QLabel(QStringLiteral("TTL"), leaseCard), 0, 2); lGrid->addWidget(leaseTtlSpin_, 0, 3);
    lGrid->addWidget(new QLabel(trText(QStringLiteral("键名")), leaseCard), 1, 0); lGrid->addWidget(leaseKeyInput_, 1, 1);
    lGrid->addWidget(new QLabel(trText(QStringLiteral("值")), leaseCard), 1, 2); lGrid->addWidget(leaseValueInput_, 1, 3);
    lGrid->addWidget(leaseOnceCheck_, 2, 0, 1, 2); lGrid->addWidget(leaseListKeysCheck_, 2, 2, 1, 2);
    lLayout->addLayout(lGrid);

    auto *lBtns = new QHBoxLayout();
    lBtns->setSpacing(8);
    auto *listBtn = makeBtn(trText(QStringLiteral("预览租约列表")), leaseCard);
    auto *grantBtn = makeBtn(trText(QStringLiteral("预览创建租约")), leaseCard, QStringLiteral("etcdDbaPreviewLeaseCreateBtn"), true);
    auto *keepBtn = makeBtn(trText(QStringLiteral("预览续期脚本")), leaseCard, QStringLiteral("etcdDbaPreviewLeaseKeepAliveBtn"));
    auto *revokeBtn = makeBtn(trText(QStringLiteral("预览撤销租约")), leaseCard, QStringLiteral("etcdDbaPreviewLeaseRevokeBtn"));
    auto *ttlBtn = makeBtn(trText(QStringLiteral("预览 TTL 查询")), leaseCard);
    auto *putBtn = makeBtn(trText(QStringLiteral("预览带租约写入")), leaseCard, QStringLiteral("etcdDbaPreviewLeasePutBtn"));
    connect(listBtn, &PushButton::clicked, this, [this] { previewLeaseListScript(); });
    connect(grantBtn, &PushButton::clicked, this, [this] { previewLeaseCreateScript(); });
    connect(keepBtn, &PushButton::clicked, this, [this] { previewLeaseKeepAliveScript(); });
    connect(revokeBtn, &PushButton::clicked, this, [this] { previewLeaseRevokeScript(); });
    connect(ttlBtn, &PushButton::clicked, this, [this] { previewLeaseTtlScript(); });
    connect(putBtn, &PushButton::clicked, this, [this] { previewLeasePutScript(); });
    lBtns->addWidget(listBtn); lBtns->addWidget(grantBtn); lBtns->addWidget(keepBtn);
    lBtns->addWidget(revokeBtn); lBtns->addWidget(ttlBtn); lBtns->addWidget(putBtn); lBtns->addStretch(1);
    lLayout->addLayout(lBtns);
    pageLayout->addWidget(leaseCard);

    auto *watchCard = makeCard(container);
    auto *wLayout = makeCardLayout(watchCard, trText(QStringLiteral("Watch 事件监听脚本生成")));
    auto *wGrid = new QGridLayout();
    wGrid->setSpacing(8);
    watchTargetInput_ = makeField(trText(QStringLiteral("监听前缀或精确键名")), watchCard,
                                  initialPrefix_.isEmpty() ? QStringLiteral("/") : initialPrefix_, QStringLiteral("etcdDbaWatchTargetInput"));
    watchRevSpin_ = makeSpin(0, 2000000000, 0, watchCard, {}, QStringLiteral("etcdDbaWatchRevSpin"));
    watchPrefixCheck_ = new CheckBox(trText(QStringLiteral("前缀监听 (--prefix)")), watchCard);
    watchPrefixCheck_->setChecked(true);
    watchPrevKvCheck_ = new CheckBox(trText(QStringLiteral("返回旧值 (--prev-kv)")), watchCard);
    watchProgressCheck_ = new CheckBox(trText(QStringLiteral("周期进度通知 (--progress-notify)")), watchCard);
    watchProgressCheck_->setChecked(true);
    wGrid->addWidget(new QLabel(trText(QStringLiteral("目标")), watchCard), 0, 0); wGrid->addWidget(watchTargetInput_, 0, 1);
    wGrid->addWidget(new QLabel(trText(QStringLiteral("起始 Rev")), watchCard), 0, 2); wGrid->addWidget(watchRevSpin_, 0, 3);
    wGrid->addWidget(watchPrefixCheck_, 1, 0, 1, 2); wGrid->addWidget(watchPrevKvCheck_, 1, 2); wGrid->addWidget(watchProgressCheck_, 1, 3);
    wLayout->addLayout(wGrid);

    auto *wBtns = new QHBoxLayout();
    wBtns->setSpacing(8);
    auto *prevWatchCmdBtn = makeBtn(trText(QStringLiteral("预览 Watch 命令")), watchCard, QStringLiteral("etcdDbaPreviewWatchCmdBtn"));
    auto *prevWatchCliBtn = makeBtn(trText(QStringLiteral("预览 Watch 脚本")), watchCard, QStringLiteral("etcdDbaPreviewWatchCliBtn"), true);
    connect(prevWatchCmdBtn, &PushButton::clicked, this, [this] { previewWatchCommand(); });
    connect(prevWatchCliBtn, &PushButton::clicked, this, [this] { previewWatchScript(); });
    wBtns->addWidget(prevWatchCmdBtn); wBtns->addWidget(prevWatchCliBtn); wBtns->addStretch(1);
    wLayout->addLayout(wBtns);
    pageLayout->addWidget(watchCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *EtcdToolsDialog::buildClusterPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *liveCard = makeCard(container);
    auto *lvLayout = makeCardLayout(liveCard, trText(QStringLiteral("在线节点探测与成员列表")));
    auto *lvBtns = new QHBoxLayout();
    lvBtns->setSpacing(8);
    memberStatusBtn_ = makeBtn(trText(QStringLiteral("采集成员状态")), liveCard, {}, true);
    healthProbeBtn_ = makeBtn(trText(QStringLiteral("健康检查")), liveCard);
    auto *prevMemberBtn = makeBtn(trText(QStringLiteral("预览成员列表 CLI")), liveCard, QStringLiteral("etcdDbaPreviewMemberListBtn"));
    auto *prevStatusBtn = makeBtn(trText(QStringLiteral("预览 Endpoint 状态 CLI")), liveCard, QStringLiteral("etcdDbaPreviewEndpointStatusBtn"));
    connect(memberStatusBtn_, &PushButton::clicked, this, [this] { onLoadMemberStatus(); });
    connect(healthProbeBtn_, &PushButton::clicked, this, [this] { onLoadHealthProbe(); });
    connect(prevMemberBtn, &PushButton::clicked, this, [this] { previewMemberListScript(); });
    connect(prevStatusBtn, &PushButton::clicked, this, [this] { previewEndpointStatusScript(); });
    lvBtns->addWidget(memberStatusBtn_); lvBtns->addWidget(healthProbeBtn_);
    lvBtns->addWidget(prevMemberBtn); lvBtns->addWidget(prevStatusBtn); lvBtns->addStretch(1);
    lvLayout->addLayout(lvBtns);
    clusterLiveSummary_ = new QLabel(trText(QStringLiteral("尚未采集在线节点状态")), liveCard);
    clusterLiveSummary_->setProperty("muted", true);
    clusterLiveSummary_->setWordWrap(true);
    lvLayout->addWidget(clusterLiveSummary_);
    pageLayout->addWidget(liveCard);

    auto *diagCard = makeCard(container);
    auto *dgLayout = makeCardLayout(diagCard, trText(QStringLiteral("Raft 与存储配额健康诊断")));
    auto *jsonRow = new QHBoxLayout();
    jsonRow->setSpacing(8);
    auto *epCol = new QVBoxLayout();
    epCol->addWidget(new QLabel(QStringLiteral("endpoint status --write-out=json"), diagCard));
    endpointStatusJsonEdit_ = makeMonoEdit(trText(QStringLiteral("粘贴 etcdctl endpoint status --cluster --write-out=json 输出")),
                                           diagCard, 110, QStringLiteral("etcdDbaEndpointStatusJsonEdit"));
    epCol->addWidget(endpointStatusJsonEdit_);
    auto *alCol = new QVBoxLayout();
    alCol->addWidget(new QLabel(QStringLiteral("alarm list --write-out=json"), diagCard));
    alarmsJsonEdit_ = makeMonoEdit(trText(QStringLiteral("可选：粘贴 etcdctl alarm list --write-out=json 输出")),
                                   diagCard, 110, QStringLiteral("etcdDbaAlarmsJsonEdit"));
    alCol->addWidget(alarmsJsonEdit_);
    jsonRow->addLayout(epCol, 2); jsonRow->addLayout(alCol, 1);
    dgLayout->addLayout(jsonRow);

    auto *dgBar = new QHBoxLayout();
    dgBar->setSpacing(8);
    defaultQuotaMbSpin_ = makeSpin(64, 65536, 2048, diagCard, QStringLiteral(" MB"));
    auto *analyzeBtn = makeBtn(trText(QStringLiteral("分析集群健康")), diagCard, QStringLiteral("etcdDbaAnalyzeHealthBtn"), true);
    healthBadge_ = makeBadgeLabel(trText(QStringLiteral("未评估")), QStringLiteral("default"), diagCard);
    healthBadge_->setObjectName(QStringLiteral("etcdDbaHealthBadge"));
    healthSummaryLabel_ = new QLabel(trText(QStringLiteral("请粘贴节点状态 JSON 后点击分析")), diagCard);
    healthSummaryLabel_->setObjectName(QStringLiteral("etcdDbaHealthSummaryLabel"));
    healthSummaryLabel_->setProperty("muted", true);
    connect(analyzeBtn, &PushButton::clicked, this, [this] { analyzeClusterHealthNow(); });
    dgBar->addWidget(new QLabel(trText(QStringLiteral("默认配额")), diagCard)); dgBar->addWidget(defaultQuotaMbSpin_);
    dgBar->addWidget(analyzeBtn); dgBar->addWidget(healthBadge_); dgBar->addWidget(healthSummaryLabel_, 1);
    dgLayout->addLayout(dgBar);
    membersTable_ = makeStyledTable(
        QStringList{QStringLiteral("Endpoint"), QStringLiteral("Member ID"), trText(QStringLiteral("版本")),
                    trText(QStringLiteral("DB 大小")), trText(QStringLiteral("实际占用")),
                    trText(QStringLiteral("Term")), trText(QStringLiteral("Raft Index")), QStringLiteral("Leader")},
        QVector<int>{170, 120, 70, 90, 90, 60, 100, 60}, QStringLiteral("etcdDbaMembersTable"), diagCard);
    membersTable_->setMinimumHeight(130);
    dgLayout->addWidget(membersTable_);
    healthAdviceEdit_ = makeMonoEdit(trText(QStringLiteral("告警与优化建议将在此显示")), diagCard, 90, QStringLiteral("etcdDbaHealthAdviceEdit"));
    healthAdviceEdit_->setReadOnly(true);
    dgLayout->addWidget(healthAdviceEdit_);
    pageLayout->addWidget(diagCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *EtcdToolsDialog::buildMaintenancePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *maintCard = makeCard(container);
    auto *mLayout = makeCardLayout(maintCard, trText(QStringLiteral("历史压缩、碎片整理与告警")));
    auto *mRow = new QHBoxLayout();
    mRow->setSpacing(8);
    compactRevSpin_ = makeSpin(1, 2000000000, 1000, maintCard, {}, QStringLiteral("etcdDbaCompactRevSpin"));
    compactPhysicalCheck_ = new CheckBox(trText(QStringLiteral("物理等待 (--physical)")), maintCard);
    defragClusterCheck_ = new CheckBox(trText(QStringLiteral("全集群整理 (--cluster)")), maintCard);
    defragClusterCheck_->setChecked(true);
    mRow->addWidget(new QLabel(trText(QStringLiteral("压缩 Revision")), maintCard)); mRow->addWidget(compactRevSpin_);
    mRow->addWidget(compactPhysicalCheck_); mRow->addWidget(defragClusterCheck_); mRow->addStretch(1);
    mLayout->addLayout(mRow);
    auto *mBtns = new QHBoxLayout();
    mBtns->setSpacing(8);
    auto *compactBtn = makeBtn(trText(QStringLiteral("预览 Compact 脚本")), maintCard, QStringLiteral("etcdDbaPreviewCompactBtn"));
    auto *defragBtn = makeBtn(trText(QStringLiteral("预览 Defrag 脚本")), maintCard, QStringLiteral("etcdDbaPreviewDefragBtn"));
    auto *alarmListBtn = makeBtn(trText(QStringLiteral("预览告警列表")), maintCard, QStringLiteral("etcdDbaPreviewAlarmListBtn"));
    auto *alarmDisarmBtn = makeBtn(trText(QStringLiteral("预览解除告警")), maintCard, QStringLiteral("etcdDbaPreviewAlarmDisarmBtn"));
    connect(compactBtn, &PushButton::clicked, this, [this] { previewCompactScript(); });
    connect(defragBtn, &PushButton::clicked, this, [this] { previewDefragScript(); });
    connect(alarmListBtn, &PushButton::clicked, this, [this] { previewAlarmListScript(); });
    connect(alarmDisarmBtn, &PushButton::clicked, this, [this] { previewAlarmDisarmScript(); });
    mBtns->addWidget(compactBtn); mBtns->addWidget(defragBtn); mBtns->addWidget(alarmListBtn); mBtns->addWidget(alarmDisarmBtn); mBtns->addStretch(1);
    mLayout->addLayout(mBtns);
    pageLayout->addWidget(maintCard);

    auto *bakCard = makeCard(container);
    auto *bLayout = makeCardLayout(bakCard, trText(QStringLiteral("Snapshot 快照备份与恢复")));
    auto *bGrid = new QGridLayout();
    bGrid->setSpacing(8);
    backupSnapshotPathInput_ = makeField(QStringLiteral("./etcd-backup.db"), bakCard, QStringLiteral("./etcd-backup.db"), QStringLiteral("etcdDbaSnapshotPathInput"));
    backupDataDirInput_ = makeField(QStringLiteral("/var/lib/etcd-restored"), bakCard, QStringLiteral("/var/lib/etcd-restored"), QStringLiteral("etcdDbaDataDirInput"));
    backupMemberNameInput_ = makeField(QStringLiteral("etcd-1"), bakCard, QStringLiteral("etcd-1"));
    backupInitialClusterInput_ = makeField(QStringLiteral("etcd-1=http://127.0.0.1:2380"), bakCard, QStringLiteral("etcd-1=http://127.0.0.1:2380"));
    backupClusterTokenInput_ = makeField(QStringLiteral("etcd-cluster-token"), bakCard, QStringLiteral("etcd-cluster-restore"));
    backupPeerUrlsInput_ = makeField(QStringLiteral("http://127.0.0.1:2380"), bakCard, QStringLiteral("http://127.0.0.1:2380"));
    backupSkipHashCheck_ = new CheckBox(trText(QStringLiteral("跳过哈希校验 (--skip-hash-check)")), bakCard);
    bGrid->addWidget(new QLabel(trText(QStringLiteral("快照路径")), bakCard), 0, 0); bGrid->addWidget(backupSnapshotPathInput_, 0, 1);
    bGrid->addWidget(new QLabel(trText(QStringLiteral("恢复目录")), bakCard), 0, 2); bGrid->addWidget(backupDataDirInput_, 0, 3);
    bGrid->addWidget(new QLabel(trText(QStringLiteral("节点名")), bakCard), 1, 0); bGrid->addWidget(backupMemberNameInput_, 1, 1);
    bGrid->addWidget(new QLabel(QStringLiteral("Cluster Token"), bakCard), 1, 2); bGrid->addWidget(backupClusterTokenInput_, 1, 3);
    bGrid->addWidget(new QLabel(QStringLiteral("Initial Cluster"), bakCard), 2, 0); bGrid->addWidget(backupInitialClusterInput_, 2, 1);
    bGrid->addWidget(new QLabel(QStringLiteral("Peer URLs"), bakCard), 2, 2); bGrid->addWidget(backupPeerUrlsInput_, 2, 3);
    bGrid->addWidget(backupSkipHashCheck_, 3, 0, 1, 4);
    bLayout->addLayout(bGrid);
    auto *bBtns = new QHBoxLayout();
    bBtns->setSpacing(8);
    auto *saveBtn = makeBtn(trText(QStringLiteral("预览快照保存")), bakCard, QStringLiteral("etcdDbaPreviewSnapshotSaveBtn"));
    auto *statusBtn = makeBtn(trText(QStringLiteral("预览快照状态")), bakCard, QStringLiteral("etcdDbaPreviewSnapshotStatusBtn"));
    auto *restoreBtn = makeBtn(trText(QStringLiteral("预览快照恢复")), bakCard, QStringLiteral("etcdDbaPreviewSnapshotRestoreBtn"));
    auto *runbookBtn = makeBtn(trText(QStringLiteral("生成运维 Runbook")), bakCard, QStringLiteral("etcdDbaPreviewRunbookBtn"), true);
    connect(saveBtn, &PushButton::clicked, this, [this] { previewSnapshotSaveScript(); });
    connect(statusBtn, &PushButton::clicked, this, [this] { previewSnapshotStatusScript(); });
    connect(restoreBtn, &PushButton::clicked, this, [this] { previewSnapshotRestoreScript(); });
    connect(runbookBtn, &PushButton::clicked, this, [this] { previewMaintenanceRunbook(); });
    bBtns->addWidget(saveBtn); bBtns->addWidget(statusBtn); bBtns->addWidget(restoreBtn); bBtns->addWidget(runbookBtn); bBtns->addStretch(1);
    bLayout->addLayout(bBtns);
    pageLayout->addWidget(bakCard);

    auto *rbacCard = makeCard(container);
    auto *rLayout = makeCardLayout(rbacCard, trText(QStringLiteral("Auth / RBAC 用户与角色脚本")));
    auto *rGrid = new QGridLayout();
    rGrid->setSpacing(8);
    rbacUserInput_ = makeField(trText(QStringLiteral("用户名")), rbacCard, QStringLiteral("app_reader"));
    rbacRoleInput_ = makeField(trText(QStringLiteral("角色名")), rbacCard, QStringLiteral("app_config_ro"));
    rbacKeyInput_ = makeField(trText(QStringLiteral("键或前缀")), rbacCard, QStringLiteral("/app/config/"));
    rbacPermSelect_ = new Select(rbacCard);
    rbacPermSelect_->addItem(QStringLiteral("read"), QStringLiteral("read"));
    rbacPermSelect_->addItem(QStringLiteral("write"), QStringLiteral("write"));
    rbacPermSelect_->addItem(QStringLiteral("readwrite"), QStringLiteral("readwrite"));
    rbacPrefixCheck_ = new CheckBox(trText(QStringLiteral("按前缀授权")), rbacCard); rbacPrefixCheck_->setChecked(true);
    rbacGrantCheck_ = new CheckBox(trText(QStringLiteral("授权/创建（取消勾选则生成撤销脚本）")), rbacCard); rbacGrantCheck_->setChecked(true);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("用户")), rbacCard), 0, 0); rGrid->addWidget(rbacUserInput_, 0, 1);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("角色")), rbacCard), 0, 2); rGrid->addWidget(rbacRoleInput_, 0, 3);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("键/前缀")), rbacCard), 1, 0); rGrid->addWidget(rbacKeyInput_, 1, 1);
    rGrid->addWidget(new QLabel(trText(QStringLiteral("权限")), rbacCard), 1, 2); rGrid->addWidget(rbacPermSelect_, 1, 3);
    rGrid->addWidget(rbacPrefixCheck_, 2, 0, 1, 2); rGrid->addWidget(rbacGrantCheck_, 2, 2, 1, 2);
    rLayout->addLayout(rGrid);
    auto *rBtns = new QHBoxLayout();
    rBtns->setSpacing(8);
    auto *userBtn = makeBtn(trText(QStringLiteral("预览用户脚本")), rbacCard, QStringLiteral("etcdDbaPreviewRbacUserBtn"));
    auto *roleBtn = makeBtn(trText(QStringLiteral("预览角色脚本")), rbacCard, QStringLiteral("etcdDbaPreviewRbacRoleBtn"));
    connect(userBtn, &PushButton::clicked, this, [this] { previewRbacUserScript(); });
    connect(roleBtn, &PushButton::clicked, this, [this] { previewRbacRoleScript(); });
    rBtns->addWidget(userBtn); rBtns->addWidget(roleBtn); rBtns->addStretch(1);
    rLayout->addLayout(rBtns);
    pageLayout->addWidget(rbacCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *EtcdToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = makeCardLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout();
    header->addWidget(makeSectionTitle(trText(QStringLiteral("命令与脚本输出控制台")), card, 0));
    header->addStretch(1);
    auto *clearBtn = makeBtn(trText(QStringLiteral("清空")), card);
    connect(clearBtn, &PushButton::clicked, this, [this] { if (consoleOutput_) consoleOutput_->clear(); });
    header->addWidget(clearBtn);
    layout->addLayout(header);
    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("etcdDbaConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *EtcdToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("etcdDbaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    cancelBtn_ = makeBtn(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    closeBtn_ = makeBtn(trText(QStringLiteral("关闭")), bar);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(footerStatus_, 1); layout->addWidget(cancelBtn_); layout->addWidget(closeBtn_);
    return bar;
}

void EtcdToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        QFrame *card = cards_.at(i);
        if (!card) continue;
        styleCardPanel(card);
        if (auto *st = card->style()) { st->unpolish(card); st->polish(card); }
        card->update();
    }
}

void EtcdToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int EtcdToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString EtcdToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void EtcdToolsDialog::setSnapshotInputs(const QString &prefix, bool keysOnly, qint64 revision) {
    if (scanPrefixInput_) scanPrefixInput_->setText(prefix);
    if (scanKeysOnlyCheck_) scanKeysOnlyCheck_->setChecked(keysOnly);
    if (scanRevisionSpin_) scanRevisionSpin_->setValue(int(std::max<qint64>(0, revision)));
}

void EtcdToolsDialog::setLeaseInputs(qint64 leaseId, qint64 ttlSeconds, const QString &key, const QString &value) {
    if (leaseIdInput_) leaseIdInput_->setText(QString::number(leaseId));
    if (leaseTtlSpin_) leaseTtlSpin_->setValue(int(std::max<qint64>(1, ttlSeconds)));
    if (!key.isEmpty() && leaseKeyInput_) leaseKeyInput_->setText(key);
    if (!value.isEmpty() && leaseValueInput_) leaseValueInput_->setText(value);
}

void EtcdToolsDialog::setClusterInputs(const QString &endpointStatusJson, const QString &alarmsJson) {
    if (endpointStatusJsonEdit_) endpointStatusJsonEdit_->setPlainText(endpointStatusJson);
    if (alarmsJsonEdit_) alarmsJsonEdit_->setPlainText(alarmsJson);
}

void EtcdToolsDialog::setDiffInputs(const QString &baselineJson, const QString &targetJson) {
    if (diffBaselineEdit_) diffBaselineEdit_->setPlainText(baselineJson);
    if (diffTargetEdit_) diffTargetEdit_->setPlainText(targetJson);
}

void EtcdToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_) return;
    if (!consoleOutput_->toPlainText().isEmpty()) consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void EtcdToolsDialog::previewText(const QString &title, const QString &body, const QString &statusMsg) {
    appendConsole(QStringLiteral("# %1\n%2").arg(title, body));
    setStatusMessage(statusMsg);
}

void EtcdToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) { footerStatus_->setText(text); setStatusLabelTone(footerStatus_, tone); }
}

void EtcdToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_) return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) { st->unpolish(statusBadge_); st->polish(statusBadge_); }
}

void EtcdToolsDialog::setHealthBadge(const QString &text, const QString &kind) {
    if (!healthBadge_) return;
    healthBadge_->setText(text);
    healthBadge_->setProperty("badgeKind", kind);
    if (auto *st = healthBadge_->style()) { st->unpolish(healthBadge_); st->polish(healthBadge_); }
}

void EtcdToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    PushButton *const btns[] = {refreshStatusBtn_, scanRunBtn_, historyLoadBtn_, memberStatusBtn_, healthProbeBtn_};
    for (PushButton *btn : btns) if (btn) btn->setEnabled(!busy);
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty()) setStatusMessage(message);
    }
}

void EtcdToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void EtcdToolsDialog::startWorker(const QString &taskLabel,
                                  std::function<void(const Cancellation &, QPointer<EtcdToolsDialog>)> task) {
    if (busy_) { setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning")); return; }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<EtcdToolsDialog> self(this);
    setBusy(true, taskLabel);
    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) QMetaObject::invokeMethod(self.data(), [self, err] {
                if (!self.isNull()) self->finishWorkerWithError(trText(QStringLiteral("任务异常：%1")).arg(err));
            }, Qt::QueuedConnection);
        } catch (...) {
            if (!self.isNull()) QMetaObject::invokeMethod(self.data(), [self] {
                if (!self.isNull()) self->finishWorkerWithError(trText(QStringLiteral("任务执行发生未知异常")));
            }, Qt::QueuedConnection);
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void EtcdToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void EtcdToolsDialog::runFetchCommand(const QString &taskLabel, const QString &title, const QString &commandJson,
                                      int maxRows, std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("# %1\n%2").arg(title, commandJson));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, commandJson, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<EtcdToolsDialog> self) mutable {
        const QueryResult res = etcdDbaExecuteCommand(prof, commandJson, cancel, limits);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (self.isNull()) return;
            if (res.cancelled) {
                const QString msg = trText(QStringLiteral("操作已取消"));
                self->appendConsole(msg);
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(msg);
            } else if (!res.error.isEmpty()) {
                self->finishWorkerWithError(res.error);
                return;
            } else if (onSuccess) onSuccess(res);
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

qint64 EtcdToolsDialog::parsedLeaseId() const {
    const QString text = leaseIdInput_ ? leaseIdInput_->text().trimmed() : QString{};
    if (text.isEmpty()) throw std::runtime_error(trText(QStringLiteral("请填写 Lease ID")).toStdString());
    bool ok = false;
    const qint64 value = text.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)
        ? text.mid(2).toLongLong(&ok, 16) : text.toLongLong(&ok, 10);
    if (!ok || value <= 0) throw std::runtime_error(trText(QStringLiteral("Lease ID 必须为有效的正整数或十六进制值")).toStdString());
    return value;
}

EtcdBackupOptions EtcdToolsDialog::currentBackupOptions() const {
    return EtcdBackupOptions{
        backupSnapshotPathInput_ ? backupSnapshotPathInput_->text().trimmed() : QString{},
        backupDataDirInput_ ? backupDataDirInput_->text().trimmed() : QString{},
        backupMemberNameInput_ ? backupMemberNameInput_->text().trimmed() : QString{},
        backupInitialClusterInput_ ? backupInitialClusterInput_->text().trimmed() : QString{},
        backupClusterTokenInput_ ? backupClusterTokenInput_->text().trimmed() : QString{},
        backupPeerUrlsInput_ ? backupPeerUrlsInput_->text().trimmed() : QString{},
        backupSkipHashCheck_ && backupSkipHashCheck_->isChecked()
    };
}

EtcdRbacOptions EtcdToolsDialog::currentRbacOptions() const {
    return EtcdRbacOptions{
        rbacUserInput_ ? rbacUserInput_->text().trimmed() : QString{},
        rbacRoleInput_ ? rbacRoleInput_->text().trimmed() : QString{},
        rbacKeyInput_ ? rbacKeyInput_->text() : QString{},
        rbacPrefixCheck_ && rbacPrefixCheck_->isChecked(),
        rbacPermSelect_ ? rbacPermSelect_->currentData().toString() : QStringLiteral("read"),
        rbacGrantCheck_ && rbacGrantCheck_->isChecked()
    };
}

void EtcdToolsDialog::previewScanCommand() {
    try {
        const qint64 rev = etcdDbaIsV2(profile_) ? 0 : scanRevisionSpin_->value();
        previewText(QStringLiteral("etcd range command"), etcdDbaBuildRangeCommand(scanPrefixInput_->text(), scanKeysOnlyCheck_->isChecked(), rev),
                    trText(QStringLiteral("已生成前缀扫描命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewScanCli() {
    try {
        previewText(QStringLiteral("etcdctl scan"), etcdDbaBuildScanCli(profile_, scanPrefixInput_->text(), scanKeysOnlyCheck_->isChecked(), scanRevisionSpin_->value()),
                    trText(QStringLiteral("已生成 etcdctl 扫描脚本预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewHistoryScript() {
    try {
        previewText(QStringLiteral("etcd history inspect"),
                    etcdDbaBuildHistoryInspectScript(profile_, historyKeyInput_->text(), historyStartRevSpin_->value(), historyEndRevSpin_->value()),
                    trText(QStringLiteral("已生成历史 Revision 检视脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewRollbackScript() {
    try {
        previewText(QStringLiteral("etcd rollback"),
                    etcdDbaBuildRollbackScript(profile_, historyKeyInput_->text(), rollbackValueInput_->text(), historyStartRevSpin_->value()),
                    trText(QStringLiteral("已生成历史 Revision 回滚脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewRollbackCommand() {
    try {
        previewText(QStringLiteral("etcd rollback txn"),
                    etcdDbaBuildRollbackPutCommand(historyKeyInput_->text(), rollbackValueInput_->text(), rollbackCurrentRevSpin_->value()),
                    trText(QStringLiteral("已生成回滚 CAS 事务命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewWatchCommand() {
    try {
        previewText(QStringLiteral("etcd watch command"),
                    etcdDbaBuildWatchCommand(watchTargetInput_->text(), watchPrefixCheck_->isChecked(), watchRevSpin_->value()),
                    trText(QStringLiteral("已生成 Watch 命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewWatchScript() {
    try {
        EtcdWatchOptions opts{watchTargetInput_->text(), watchPrefixCheck_->isChecked(), watchRevSpin_->value(),
                              watchPrevKvCheck_->isChecked(), watchProgressCheck_->isChecked(), false};
        previewText(QStringLiteral("etcdctl watch"), etcdDbaBuildWatchCli(profile_, opts),
                    trText(QStringLiteral("已生成 Watch 监听脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewLeaseListScript() {
    previewText(QStringLiteral("etcdctl lease list"), etcdDbaBuildLeaseListCli(profile_), trText(QStringLiteral("已生成租约列表脚本")));
}
void EtcdToolsDialog::previewLeaseCreateScript() {
    try {
        previewText(QStringLiteral("etcdctl lease grant"), etcdDbaBuildLeaseCreateCli(profile_, leaseTtlSpin_->value()),
                    trText(QStringLiteral("已生成租约创建脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewLeaseKeepAliveScript() {
    try {
        previewText(QStringLiteral("etcdctl lease keep-alive"), etcdDbaBuildLeaseKeepAliveCli(profile_, parsedLeaseId(), leaseOnceCheck_->isChecked()),
                    trText(QStringLiteral("已生成租约续期脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewLeaseRevokeScript() {
    try {
        previewText(QStringLiteral("etcdctl lease revoke"), etcdDbaBuildLeaseRevokeCli(profile_, parsedLeaseId()),
                    trText(QStringLiteral("已生成租约撤销脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewLeaseTtlScript() {
    try {
        previewText(QStringLiteral("etcdctl lease timetolive"), etcdDbaBuildLeaseTimeToLiveCli(profile_, parsedLeaseId(), leaseListKeysCheck_->isChecked()),
                    trText(QStringLiteral("已生成租约 TTL 查询脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewLeasePutScript() {
    try {
        EtcdLeaseRequest req;
        if (leaseIdInput_ && !leaseIdInput_->text().trimmed().isEmpty()) req.leaseId = parsedLeaseId();
        req.ttlSeconds = leaseTtlSpin_->value();
        req.key = leaseKeyInput_->text();
        req.value = leaseValueInput_->text();
        previewText(QStringLiteral("etcdctl put --lease"), etcdDbaBuildLeasePutCli(profile_, req),
                    trText(QStringLiteral("已生成带租约写入脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewMemberListScript() {
    previewText(QStringLiteral("etcdctl member list"), etcdDbaBuildMemberListCli(profile_), trText(QStringLiteral("已生成成员列表脚本")));
}
void EtcdToolsDialog::previewEndpointStatusScript() {
    previewText(QStringLiteral("etcdctl endpoint status"), etcdDbaBuildEndpointStatusCli(profile_, true), trText(QStringLiteral("已生成节点状态查询脚本")));
}
void EtcdToolsDialog::previewCompactScript() {
    try {
        previewText(QStringLiteral("etcdctl compact"), etcdDbaBuildCompactCli(profile_, compactRevSpin_->value(), compactPhysicalCheck_->isChecked()),
                    trText(QStringLiteral("已生成历史压缩脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewDefragScript() {
    previewText(QStringLiteral("etcdctl defrag"), etcdDbaBuildDefragCli(profile_, defragClusterCheck_->isChecked()), trText(QStringLiteral("已生成碎片整理脚本")));
}
void EtcdToolsDialog::previewAlarmListScript() {
    previewText(QStringLiteral("etcdctl alarm list"), etcdDbaBuildAlarmListCli(profile_), trText(QStringLiteral("已生成告警列表脚本")));
}
void EtcdToolsDialog::previewAlarmDisarmScript() {
    previewText(QStringLiteral("etcdctl alarm disarm"), etcdDbaBuildAlarmDisarmCli(profile_), trText(QStringLiteral("已生成告警解除脚本")));
}
void EtcdToolsDialog::previewSnapshotSaveScript() {
    try {
        previewText(QStringLiteral("etcdctl snapshot save"), etcdDbaBuildSnapshotSaveCli(profile_, backupSnapshotPathInput_->text()),
                    trText(QStringLiteral("已生成快照备份脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewSnapshotStatusScript() {
    try {
        previewText(QStringLiteral("etcdutl snapshot status"), etcdDbaBuildSnapshotStatusCli(backupSnapshotPathInput_->text()),
                    trText(QStringLiteral("已生成快照校验脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewSnapshotRestoreScript() {
    try {
        previewText(QStringLiteral("etcdutl snapshot restore"), etcdDbaBuildSnapshotRestoreCli(currentBackupOptions()),
                    trText(QStringLiteral("已生成快照恢复脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewRbacUserScript() {
    try {
        previewText(QStringLiteral("etcdctl user RBAC"), etcdDbaBuildRbacUserScript(profile_, currentRbacOptions()),
                    trText(QStringLiteral("已生成用户权限脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewRbacRoleScript() {
    try {
        previewText(QStringLiteral("etcdctl role RBAC"), etcdDbaBuildRbacRoleScript(profile_, currentRbacOptions()),
                    trText(QStringLiteral("已生成角色权限脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void EtcdToolsDialog::previewMaintenanceRunbook() {
    try {
        previewText(QStringLiteral("etcd maintenance runbook"),
                    etcdDbaBuildMaintenanceRunbook(profile_, compactRevSpin_->value(), backupSnapshotPathInput_->text()),
                    trText(QStringLiteral("已生成集群维护 Runbook")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void EtcdToolsDialog::onRunScan() {
    try {
        const qint64 rev = etcdDbaIsV2(profile_) ? 0 : scanRevisionSpin_->value();
        runFetchCommand(trText(QStringLiteral("正在扫描前缀键值")), QStringLiteral("scan"),
                        etcdDbaBuildRangeCommand(scanPrefixInput_->text(), scanKeysOnlyCheck_->isChecked(), rev), 200,
                        [this](const QueryResult &res) {
            lastScanEntries_ = etcdDbaParseRangeResult(res);
            populateScanTable(lastScanEntries_);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已扫描 %1 个键")).arg(int(lastScanEntries_.size())));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void EtcdToolsDialog::onExportJsonSnapshot() {
    previewText(QStringLiteral("JSON snapshot"), exportEtcdSnapshotJson(lastScanEntries_, scanPrefixInput_->text(), scanRevisionSpin_->value()),
                trText(QStringLiteral("已生成 JSON 快照（%1 个键）")).arg(int(lastScanEntries_.size())));
}
void EtcdToolsDialog::onExportYamlSnapshot() {
    previewText(QStringLiteral("YAML snapshot"), exportEtcdSnapshotYaml(lastScanEntries_, scanPrefixInput_->text(), scanRevisionSpin_->value()),
                trText(QStringLiteral("已生成 YAML 快照（%1 个键）")).arg(int(lastScanEntries_.size())));
}
void EtcdToolsDialog::onLoadCurrentAsBaseline() {
    if (diffBaselineEdit_) diffBaselineEdit_->setPlainText(exportEtcdSnapshotJson(lastScanEntries_, scanPrefixInput_->text(), scanRevisionSpin_->value()));
    setStatusMessage(trText(QStringLiteral("已将当前扫描结果载入基线快照")));
}
void EtcdToolsDialog::onLoadCurrentAsTarget() {
    if (diffTargetEdit_) diffTargetEdit_->setPlainText(exportEtcdSnapshotJson(lastScanEntries_, scanPrefixInput_->text(), scanRevisionSpin_->value()));
    setStatusMessage(trText(QStringLiteral("已将当前扫描结果载入目标快照")));
}

void EtcdToolsDialog::runSnapshotDiffNow() {
    QString errA, errB;
    const auto base = parseEtcdSnapshotJson(diffBaselineEdit_ ? diffBaselineEdit_->toPlainText() : QString{}, &errA);
    if (!errA.isEmpty()) { setStatusMessage(trText(QStringLiteral("基线快照无效：%1")).arg(errA), QStringLiteral("danger")); return; }
    const auto target = parseEtcdSnapshotJson(diffTargetEdit_ ? diffTargetEdit_->toPlainText() : QString{}, &errB);
    if (!errB.isEmpty()) { setStatusMessage(trText(QStringLiteral("目标快照无效：%1")).arg(errB), QStringLiteral("danger")); return; }
    const EtcdSnapshotDiff diff = diffEtcdSnapshots(base, target);
    populateDiffTable(diff);
    const QString summary = trText(QStringLiteral("新增 %1 · 删除 %2 · 变更 %3 · 未变 %4"))
        .arg(diff.addedCount).arg(diff.removedCount).arg(diff.modifiedCount).arg(diff.unchangedCount);
    if (diffSummaryLabel_) diffSummaryLabel_->setText(summary);
    if (!diff.unifiedDiff.isEmpty()) previewText(QStringLiteral("snapshot unified diff"), diff.unifiedDiff, summary);
    else setStatusMessage(summary);
}

void EtcdToolsDialog::onLoadRevisionValue() {
    try {
        const qint64 rev = etcdDbaIsV2(profile_) ? 0 : historyStartRevSpin_->value();
        runFetchCommand(trText(QStringLiteral("正在读取目标 Revision 键值")), QStringLiteral("get revision"),
                        etcdDbaBuildGetCommand(historyKeyInput_->text(), rev), 10, [this](const QueryResult &res) {
            const auto entries = etcdDbaParseRangeResult(res);
            if (!entries.isEmpty() && rollbackValueInput_) {
                rollbackValueInput_->setText(entries.first().value);
                appendConsole(QStringLiteral("%1 = %2").arg(entries.first().key, entries.first().value));
            }
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(formatResultSummary(res));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void EtcdToolsDialog::onRefreshStatus() {
    runFetchCommand(trText(QStringLiteral("正在刷新 Etcd 版本状态")), QStringLiteral("status"),
                    etcdDbaBuildStatusCommand(), 10, [this](const QueryResult &res) {
        if (!res.rows.isEmpty() && int(res.rows.first().size()) >= 3 && clusterLiveSummary_) {
            const auto &row = res.rows.first();
            const QString msg = trText(QStringLiteral("服务版本：%1  ·  集群版本：%2  ·  API：%3"))
                .arg(row.at(0).toString(), row.at(1).toString(), row.at(2).toString());
            clusterLiveSummary_->setText(msg);
            appendConsole(msg);
        }
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(formatResultSummary(res));
    });
}

void EtcdToolsDialog::onLoadMemberStatus() {
    runFetchCommand(trText(QStringLiteral("正在采集成员状态")), QStringLiteral("memberStatus"),
                    etcdDbaBuildMemberStatusCommand(), 50, [this](const QueryResult &res) {
        const EtcdMemberHealth m = etcdDbaParseMemberStatusResult(res, etcdDbaFormatEndpoint(profile_));
        populateMembersTable(QVector<EtcdMemberHealth>{m});
        if (clusterLiveSummary_) {
            clusterLiveSummary_->setText(trText(QStringLiteral("成员 %1 · 版本 %2 · DB 大小 %3 · Term %4 · Index %5"))
                .arg(m.memberId.isEmpty() ? QStringLiteral("-") : m.memberId,
                     m.version.isEmpty() ? QStringLiteral("-") : m.version, formatBytes(m.dbSizeBytes))
                .arg(m.raftTerm).arg(m.raftIndex));
        }
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(formatResultSummary(res));
    });
}

void EtcdToolsDialog::onLoadHealthProbe() {
    runFetchCommand(trText(QStringLiteral("正在执行健康检查")), QStringLiteral("health"),
                    etcdDbaBuildHealthCommand(), 20, [this](const QueryResult &res) {
        QStringList kvs;
        for (int r = 0; r < int(res.rows.size()); ++r)
            if (int(res.rows.at(r).size()) >= 2)
                kvs.append(QStringLiteral("%1=%2").arg(res.rows.at(r).at(0).toString(), res.rows.at(r).at(1).toString()));
        const QString msg = kvs.isEmpty() ? formatResultSummary(res) : kvs.join(QStringLiteral(", "));
        if (clusterLiveSummary_) clusterLiveSummary_->setText(msg);
        appendConsole(msg);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(msg);
    });
}

void EtcdToolsDialog::analyzeClusterHealthNow() {
    QString err, alarmErr;
    const auto members = etcdDbaParseEndpointStatusJson(endpointStatusJsonEdit_ ? endpointStatusJsonEdit_->toPlainText() : QString{}, &err);
    if (!err.isEmpty()) { setStatusMessage(err, QStringLiteral("danger")); return; }
    QVector<EtcdAlarmEntry> alarms;
    const QString alarmText = alarmsJsonEdit_ ? alarmsJsonEdit_->toPlainText().trimmed() : QString{};
    if (!alarmText.isEmpty()) {
        alarms = etcdDbaParseAlarmsJson(alarmText, &alarmErr);
        if (!alarmErr.isEmpty()) { setStatusMessage(alarmErr, QStringLiteral("danger")); return; }
    }
    const qint64 defaultQuotaBytes = qint64(defaultQuotaMbSpin_ ? defaultQuotaMbSpin_->value() : 2048) * 1024LL * 1024LL;
    const EtcdClusterHealthReport report = analyzeEtcdClusterHealth(members, alarms, defaultQuotaBytes);
    populateMembersTable(members);
    if (report.severity == EtcdClusterHealthReport::Severity::Critical) setHealthBadge(trText(QStringLiteral("严重")), QStringLiteral("danger"));
    else if (report.severity == EtcdClusterHealthReport::Severity::Warning) setHealthBadge(trText(QStringLiteral("预警")), QStringLiteral("warning"));
    else setHealthBadge(trText(QStringLiteral("健康")), QStringLiteral("success"));

    const QString summary = trText(QStringLiteral("成员 %1 · Leader %2 · 最高配额占用 %3% · Term 差 %4 · Index 差 %5 · 告警 %6"))
        .arg(report.totalMembers)
        .arg(report.hasLeader ? trText(QStringLiteral("正常")) : trText(QStringLiteral("缺失")))
        .arg(QString::number(report.maxQuotaUsagePercent, 'f', 1))
        .arg(report.maxRaftTermSpread).arg(report.maxRaftIndexLag).arg(report.alarmCount);
    if (healthSummaryLabel_) healthSummaryLabel_->setText(summary);
    QStringList adviceLines;
    if (report.warnings.isEmpty()) adviceLines.append(trText(QStringLiteral("未检测到异常风险。")));
    else for (int i = 0; i < int(report.warnings.size()); ++i) adviceLines.append(QStringLiteral("[!] ") + report.warnings.at(i));
    for (int i = 0; i < int(report.recommendations.size()); ++i) adviceLines.append(QStringLiteral("-> ") + report.recommendations.at(i));
    const QString adviceText = adviceLines.join(QLatin1Char('\n'));
    if (healthAdviceEdit_) healthAdviceEdit_->setPlainText(adviceText);
    previewText(QStringLiteral("cluster health report"), summary + QLatin1Char('\n') + adviceText, summary);
}

void EtcdToolsDialog::populateScanTable(const QVector<EtcdKvEntry> &entries) {
    if (!scanTable_) return;
    scanTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter};
    for (int r = 0; r < int(entries.size()); ++r) {
        const EtcdKvEntry &e = entries.at(r);
        setRowValues(scanTable_, r, QStringList{e.key, e.value, QString::number(e.modRevision), QString::number(e.createRevision), QString::number(e.leaseId)}, aligns);
    }
}

void EtcdToolsDialog::populateDiffTable(const EtcdSnapshotDiff &diff) {
    if (!diffTable_) return;
    diffTable_->setRowCount(int(diff.entries.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(diff.entries.size()); ++r) {
        const EtcdDiffEntry &d = diff.entries.at(r);
        setRowValues(diffTable_, r, QStringList{diffKindLabel(d.kind), d.key,
            d.baselineModRev > 0 ? QString::number(d.baselineModRev) : QStringLiteral("-"),
            d.targetModRev > 0 ? QString::number(d.targetModRev) : QStringLiteral("-"),
            d.baselineValue, d.targetValue}, aligns);
    }
}

void EtcdToolsDialog::populateMembersTable(const QVector<EtcdMemberHealth> &members) {
    if (!membersTable_) return;
    membersTable_->setRowCount(int(members.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignCenter};
    for (int r = 0; r < int(members.size()); ++r) {
        const EtcdMemberHealth &m = members.at(r);
        setRowValues(membersTable_, r, QStringList{m.endpoint, m.memberId, m.version, formatBytes(m.dbSizeBytes),
            formatBytes(m.dbSizeInUseBytes), QString::number(m.raftTerm), QString::number(m.raftIndex),
            m.isLeader ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"))}, aligns);
    }
}

} // namespace quesail::ui
