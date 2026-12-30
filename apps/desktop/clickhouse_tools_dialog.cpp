// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "clickhouse_tools_dialog.hpp"
#include "dba_cluster_attach.hpp"

#include "olap_deep_ops_widgets.hpp"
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
#include <QLabel>
#include <QMetaObject>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTabWidget>
#include <QThread>
#include <QVBoxLayout>

#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

QString formatBytes(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0)
        return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    const double gb = mb / 1024.0;
    if (gb < 1024.0)
        return QStringLiteral("%1 GB").arg(QString::number(gb, 'f', 2));
    return QStringLiteral("%1 TB").arg(QString::number(gb / 1024.0, 'f', 2));
}

QTableWidgetItem *makeTextItem(const QString &text,
                               Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(align);
    return item;
}

QLabel *makeSectionTitle(const QString &text, QWidget *parent, int deltaPx = 1) {
    auto *label = new QLabel(text, parent);
    applyRelativeFont(label, deltaPx, true);
    return label;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    if (!title.isEmpty())
        layout->addWidget(makeSectionTitle(title, card));
    return layout;
}

void setRowValues(QTableWidget *table,
                  int row,
                  const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size()))
            ? aligns.at(c)
            : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString yesNoText(bool value) {
    return value ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
}
QString numText(qint64 value) { return QString::number(value); }
QString fixedText(double value, int prec = 2) { return QString::number(value, 'f', prec); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty()
        ? QStringLiteral("127.0.0.1")
        : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty()
        ? QStringLiteral("default")
        : profile.database.trimmed();
    const QString user = profile.user.trimmed().isEmpty()
        ? QStringLiteral("default")
        : profile.user.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2@%3:%4  ·  %5").arg(name, user, host).arg(profile.port).arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows)
        .arg(int(res.rows.size()))
        .arg(res.elapsedMs);
}

} // namespace

ClickHouseToolsDialog::ClickHouseToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("clickHouseToolsDialog"));
    setWindowTitle(trText(QStringLiteral("ClickHouse DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

ClickHouseToolsDialog::~ClickHouseToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void ClickHouseToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("clickHouseSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("分区与段健康")),
        trText(QStringLiteral("合并与 Mutation")),
        trText(QStringLiteral("副本与集群存储")),
        trText(QStringLiteral("慢查询与进程查杀"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("clickHousePages"));
    auto wrapTab = [&](QWidget *mainPage, const QString &mainLabel, QWidget *extra, const QString &extraLabel) {
        auto *tabs = new QTabWidget(pages_);
        tabs->addTab(mainPage, mainLabel);
        tabs->addTab(extra, extraLabel);
        return tabs;
    };
    skewWidget_ = new OlapPartitionSkewWidget(DatabaseKind::ClickHouse, pages_);
    jobMonitor_ = new OlapLoadJobMonitorWidget(DatabaseKind::ClickHouse, pages_);
    connect(skewWidget_, &OlapPartitionSkewWidget::copySqlRequested, this, [this](const QString &sql) {
        previewSqlText(trText(QStringLiteral("分区健康诊断 SQL")), sql, trText(QStringLiteral("已生成并复制诊断 SQL")));
    });
    connect(jobMonitor_, &OlapLoadJobMonitorWidget::refreshRequested, this, [this] { onLoadMutations(); });
    pages_->addWidget(wrapTab(buildPartsPage(), trText(QStringLiteral("分区与段")), skewWidget_, trText(QStringLiteral("倾斜与健康分析"))));
    pages_->addWidget(wrapTab(buildMergesAndMutationsPage(), trText(QStringLiteral("合并与 Mutation")), jobMonitor_, trText(QStringLiteral("作业监控"))));
    pages_->addWidget(buildReplicasAndStoragePage());
    pages_->addWidget(buildQueriesAndProcessesPage());
    topLayout->addWidget(pages_, 1);
    attachClusterPagesToDbaDialog(sidebar_, pages_, profile_, [this](const QString &msg) { appendConsole(msg); });

    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    sidebar_->setCurrentRow(0);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{500, 140});

    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *ClickHouseToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *ClickHouseToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *ClickHouseToolsDialog::makeStyledTable(const QStringList &headers,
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
    table->verticalHeader()->setDefaultSectionSize(30);
    table->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i) {
        if (widths.at(i) > 0)
            table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *ClickHouseToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("ClickHouse DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("clickHouseStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("clickHouseRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *ClickHouseToolsDialog::buildPartsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: system.parts summary
    auto *partsCard = makeCard(container);
    auto *pLayout = makeCardLayout(partsCard);
    auto *pHeader = new QHBoxLayout();
    pHeader->addWidget(makeSectionTitle(trText(QStringLiteral("分区与活跃段概览 (system.parts)")), partsCard));
    pHeader->addStretch(1);
    auto *partsPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), partsCard);
    partsPreviewBtn->setObjectName(QStringLiteral("clickHousePreviewPartsBtn"));
    connect(partsPreviewBtn, &PushButton::clicked, this, [this] { previewPartsSummarySql(); });
    partsLoadBtn_ = new PushButton(trText(QStringLiteral("加载分区")), partsCard);
    partsLoadBtn_->setProperty("primary", true);
    connect(partsLoadBtn_, &PushButton::clicked, this, [this] { onLoadPartsSummary(); });
    pHeader->addWidget(partsPreviewBtn);
    pHeader->addWidget(partsLoadBtn_);
    pLayout->addLayout(pHeader);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("数据库")), partsCard));
    partsDbInput_ = new TextInput(partsCard);
    partsDbInput_->setPlaceholderText(trText(QStringLiteral("全部数据库")));
    partsDbInput_->setText(profile_.database.trimmed());
    filterRow->addWidget(partsDbInput_, 1);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("表名")), partsCard));
    partsTableInput_ = new TextInput(partsCard);
    partsTableInput_->setPlaceholderText(trText(QStringLiteral("全部表")));
    filterRow->addWidget(partsTableInput_, 1);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("行数上限")), partsCard));
    partsLimitSpin_ = new NumberInput(partsCard);
    partsLimitSpin_->setRange(1, 500);
    partsLimitSpin_->setValue(200);
    filterRow->addWidget(partsLimitSpin_);
    pLayout->addLayout(filterRow);

    partsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("分区")), trText(QStringLiteral("段数")),
                    trText(QStringLiteral("行数")), trText(QStringLiteral("磁盘字节")),
                    trText(QStringLiteral("解压字节")), trText(QStringLiteral("压缩比")),
                    trText(QStringLiteral("最早时间")), trText(QStringLiteral("最晚时间"))},
        QVector<int>{100, 130, 100, 64, 90, 96, 96, 72, 130, 130}, QStringLiteral("clickHousePartsTable"), partsCard);
    partsTable_->setMinimumHeight(210);
    connect(partsTable_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) {
                if (row < 0 || row >= int(partsEntries_.size()))
                    return;
                const auto &item = partsEntries_.at(row);
                partOpDbInput_->setText(item.database);
                partOpTableInput_->setText(item.table);
                partOpIdInput_->setText(item.partition);
            });
    pLayout->addWidget(partsTable_);
    pageLayout->addWidget(partsCard);

    // Card 2: Partition operations
    auto *opCard = makeCard(container);
    auto *oLayout = makeCardLayout(opCard, trText(QStringLiteral("分区维护操作 (OPTIMIZE / DETACH / ATTACH / DROP)")));
    auto *opForm = new QFormLayout();
    opForm->setSpacing(10);
    partOpDbInput_ = new TextInput(opCard);
    partOpDbInput_->setText(profile_.database.trimmed());
    partOpTableInput_ = new TextInput(opCard);
    partOpIdInput_ = new TextInput(opCard);
    partOpIdInput_->setPlaceholderText(trText(QStringLiteral("例如 202601（OPTIMIZE 可留空表示整表）")));
    partOptimizeFinalCheck_ = new CheckBox(trText(QStringLiteral("OPTIMIZE 时附加 FINAL")), opCard);
    partOptimizeFinalCheck_->setChecked(true);
    opForm->addRow(trText(QStringLiteral("数据库名")), partOpDbInput_);
    opForm->addRow(trText(QStringLiteral("表名")), partOpTableInput_);
    opForm->addRow(trText(QStringLiteral("分区 ID")), partOpIdInput_);
    opForm->addRow(QString{}, partOptimizeFinalCheck_);
    oLayout->addLayout(opForm);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *optPrev = new PushButton(trText(QStringLiteral("预览 OPTIMIZE")), opCard);
    optPrev->setObjectName(QStringLiteral("clickHousePreviewOptimizeBtn"));
    connect(optPrev, &PushButton::clicked, this, [this] { previewPartitionActionSql(QStringLiteral("optimize")); });
    partOptimizeBtn_ = new PushButton(trText(QStringLiteral("执行 OPTIMIZE")), opCard);
    partOptimizeBtn_->setProperty("primary", true);
    connect(partOptimizeBtn_, &PushButton::clicked, this, [this] { onExecutePartitionAction(QStringLiteral("optimize")); });

    auto *detPrev = new PushButton(trText(QStringLiteral("预览 DETACH")), opCard);
    detPrev->setObjectName(QStringLiteral("clickHousePreviewDetachBtn"));
    connect(detPrev, &PushButton::clicked, this, [this] { previewPartitionActionSql(QStringLiteral("detach")); });
    partDetachBtn_ = new PushButton(trText(QStringLiteral("卸载分区")), opCard);
    connect(partDetachBtn_, &PushButton::clicked, this, [this] { onExecutePartitionAction(QStringLiteral("detach")); });

    auto *attPrev = new PushButton(trText(QStringLiteral("预览 ATTACH")), opCard);
    attPrev->setObjectName(QStringLiteral("clickHousePreviewAttachBtn"));
    connect(attPrev, &PushButton::clicked, this, [this] { previewPartitionActionSql(QStringLiteral("attach")); });
    partAttachBtn_ = new PushButton(trText(QStringLiteral("挂载分区")), opCard);
    connect(partAttachBtn_, &PushButton::clicked, this, [this] { onExecutePartitionAction(QStringLiteral("attach")); });

    auto *dropPrev = new PushButton(trText(QStringLiteral("预览 DROP")), opCard);
    dropPrev->setObjectName(QStringLiteral("clickHousePreviewDropBtn"));
    connect(dropPrev, &PushButton::clicked, this, [this] { previewPartitionActionSql(QStringLiteral("drop")); });
    partDropBtn_ = new PushButton(trText(QStringLiteral("删除分区")), opCard);
    connect(partDropBtn_, &PushButton::clicked, this, [this] { onExecutePartitionAction(QStringLiteral("drop")); });

    btnRow->addWidget(optPrev);
    btnRow->addWidget(partOptimizeBtn_);
    btnRow->addWidget(detPrev);
    btnRow->addWidget(partDetachBtn_);
    btnRow->addStretch(1);
    oLayout->addLayout(btnRow);

    auto *btnRow2 = new QHBoxLayout();
    btnRow2->setSpacing(8);
    btnRow2->addWidget(attPrev);
    btnRow2->addWidget(partAttachBtn_);
    btnRow2->addWidget(dropPrev);
    btnRow2->addWidget(partDropBtn_);
    btnRow2->addStretch(1);
    oLayout->addLayout(btnRow2);

    pageLayout->addWidget(opCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ClickHouseToolsDialog::buildMergesAndMutationsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: system.merges
    auto *mergeCard = makeCard(container);
    auto *mLayout = makeCardLayout(mergeCard);
    auto *mHeader = new QHBoxLayout();
    mHeader->addWidget(makeSectionTitle(trText(QStringLiteral("活跃后台合并 (system.merges)")), mergeCard));
    mHeader->addStretch(1);
    auto *mPrevBtn = new PushButton(trText(QStringLiteral("预览 SQL")), mergeCard);
    connect(mPrevBtn, &PushButton::clicked, this, [this] {
        try {
            previewSqlText(QStringLiteral("Active Merges"),
                           buildClickHouseMergesSql(mergeDbInput_->text(), mergeLimitSpin_->value()),
                           trText(QStringLiteral("已生成活跃合并查询 SQL 预览")));
        } catch (const std::exception &e) {
            setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        }
    });
    mergesLoadBtn_ = new PushButton(trText(QStringLiteral("刷新合并")), mergeCard);
    mergesLoadBtn_->setProperty("primary", true);
    connect(mergesLoadBtn_, &PushButton::clicked, this, [this] { onLoadMerges(); });
    mHeader->addWidget(mPrevBtn);
    mHeader->addWidget(mergesLoadBtn_);
    mLayout->addLayout(mHeader);

    auto *mFilter = new QHBoxLayout();
    mFilter->setSpacing(8);
    mFilter->addWidget(new QLabel(trText(QStringLiteral("数据库")), mergeCard));
    mergeDbInput_ = new TextInput(mergeCard);
    mergeDbInput_->setPlaceholderText(trText(QStringLiteral("全部数据库")));
    mFilter->addWidget(mergeDbInput_, 1);
    mFilter->addWidget(new QLabel(trText(QStringLiteral("行数上限")), mergeCard));
    mergeLimitSpin_ = new NumberInput(mergeCard);
    mergeLimitSpin_->setRange(1, 500);
    mergeLimitSpin_->setValue(100);
    mFilter->addWidget(mergeLimitSpin_);
    mLayout->addLayout(mFilter);

    mergesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("目标段")), trText(QStringLiteral("耗时(秒)")),
                    trText(QStringLiteral("进度")), trText(QStringLiteral("段数")),
                    trText(QStringLiteral("已读行")), trText(QStringLiteral("已写行")),
                    trText(QStringLiteral("内存")), trText(QStringLiteral("Mutation"))},
        QVector<int>{95, 115, 120, 74, 72, 54, 80, 80, 84, 72}, QStringLiteral("clickHouseMergesTable"), mergeCard);
    mergesTable_->setMinimumHeight(150);
    mLayout->addWidget(mergesTable_);
    pageLayout->addWidget(mergeCard);

    // Card 2: system.mutations + KILL MUTATION
    auto *mutCard = makeCard(container);
    auto *muLayout = makeCardLayout(mutCard);
    auto *muHeader = new QHBoxLayout();
    muHeader->addWidget(makeSectionTitle(trText(QStringLiteral("Mutation 进度与失败排查 (system.mutations)")), mutCard));
    muHeader->addStretch(1);
    auto *muPrevBtn = new PushButton(trText(QStringLiteral("预览 SQL")), mutCard);
    connect(muPrevBtn, &PushButton::clicked, this, [this] {
        try {
            previewSqlText(QStringLiteral("Mutations"),
                           buildClickHouseMutationsSql(mutDbInput_->text(),
                                                       mutIncompleteOnlyCheck_->isChecked(),
                                                       mutLimitSpin_->value()),
                           trText(QStringLiteral("已生成 Mutation 查询 SQL 预览")));
        } catch (const std::exception &e) {
            setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        }
    });
    mutationsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新 Mutation")), mutCard);
    mutationsLoadBtn_->setProperty("primary", true);
    connect(mutationsLoadBtn_, &PushButton::clicked, this, [this] { onLoadMutations(); });
    muHeader->addWidget(muPrevBtn);
    muHeader->addWidget(mutationsLoadBtn_);
    muLayout->addLayout(muHeader);

    auto *muFilter = new QHBoxLayout();
    muFilter->setSpacing(8);
    muFilter->addWidget(new QLabel(trText(QStringLiteral("数据库")), mutCard));
    mutDbInput_ = new TextInput(mutCard);
    mutDbInput_->setPlaceholderText(trText(QStringLiteral("全部数据库")));
    muFilter->addWidget(mutDbInput_, 1);
    mutIncompleteOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅显示未完成")), mutCard);
    mutIncompleteOnlyCheck_->setChecked(false);
    muFilter->addWidget(mutIncompleteOnlyCheck_);
    muFilter->addWidget(new QLabel(trText(QStringLiteral("行数上限")), mutCard));
    mutLimitSpin_ = new NumberInput(mutCard);
    mutLimitSpin_->setRange(1, 500);
    mutLimitSpin_->setValue(100);
    muFilter->addWidget(mutLimitSpin_);
    muLayout->addLayout(muFilter);

    mutationsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("Mutation ID")), trText(QStringLiteral("完成")),
                    trText(QStringLiteral("待处理段")), trText(QStringLiteral("创建时间")),
                    trText(QStringLiteral("命令")), trText(QStringLiteral("最近失败原因"))},
        QVector<int>{90, 110, 110, 56, 70, 130, 170, 160}, QStringLiteral("clickHouseMutationsTable"), mutCard);
    mutationsTable_->setMinimumHeight(165);
    connect(mutationsTable_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) {
                if (row < 0 || row >= int(mutationEntries_.size()))
                    return;
                const auto &item = mutationEntries_.at(row);
                killMutDbInput_->setText(item.database);
                killMutTableInput_->setText(item.table);
                killMutIdInput_->setText(item.mutationId);
            });
    muLayout->addWidget(mutationsTable_);
    pageLayout->addWidget(mutCard);

    // Card 3: KILL MUTATION
    auto *killCard = makeCard(container);
    auto *kLayout = makeCardLayout(killCard, trText(QStringLiteral("终止异常 Mutation (KILL MUTATION)")));
    auto *kForm = new QFormLayout();
    kForm->setSpacing(10);
    killMutDbInput_ = new TextInput(killCard);
    killMutTableInput_ = new TextInput(killCard);
    killMutIdInput_ = new TextInput(killCard);
    killMutIdInput_->setPlaceholderText(trText(QStringLiteral("例如 mutation_123.txt")));
    kForm->addRow(trText(QStringLiteral("数据库名")), killMutDbInput_);
    kForm->addRow(trText(QStringLiteral("表名")), killMutTableInput_);
    kForm->addRow(trText(QStringLiteral("Mutation ID")), killMutIdInput_);
    kLayout->addLayout(kForm);

    auto *kBtns = new QHBoxLayout();
    auto *kPrev = new PushButton(trText(QStringLiteral("预览 SQL")), killCard);
    kPrev->setObjectName(QStringLiteral("clickHousePreviewKillMutationBtn"));
    connect(kPrev, &PushButton::clicked, this, [this] { previewKillMutationSql(); });
    killMutExecBtn_ = new PushButton(trText(QStringLiteral("终止 Mutation")), killCard);
    killMutExecBtn_->setProperty("primary", true);
    connect(killMutExecBtn_, &PushButton::clicked, this, [this] { onExecuteKillMutation(); });
    kBtns->addWidget(kPrev);
    kBtns->addWidget(killMutExecBtn_);
    kBtns->addStretch(1);
    kLayout->addLayout(kBtns);
    pageLayout->addWidget(killCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ClickHouseToolsDialog::buildReplicasAndStoragePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: system.replicas
    auto *repCard = makeCard(container);
    auto *rLayout = makeCardLayout(repCard);
    auto *rHeader = new QHBoxLayout();
    rHeader->addWidget(makeSectionTitle(trText(QStringLiteral("副本健康状态 (system.replicas)")), repCard));
    rHeader->addStretch(1);
    replicaDbInput_ = new TextInput(repCard);
    replicaDbInput_->setPlaceholderText(trText(QStringLiteral("数据库过滤")));
    replicaDbInput_->setMaximumWidth(150);
    rHeader->addWidget(replicaDbInput_);
    auto *rPrevBtn = new PushButton(trText(QStringLiteral("预览 SQL")), repCard);
    rPrevBtn->setObjectName(QStringLiteral("clickHousePreviewReplicasBtn"));
    connect(rPrevBtn, &PushButton::clicked, this, [this] { previewReplicasSql(); });
    replicasLoadBtn_ = new PushButton(trText(QStringLiteral("刷新副本")), repCard);
    replicasLoadBtn_->setProperty("primary", true);
    connect(replicasLoadBtn_, &PushButton::clicked, this, [this] { onLoadReplicas(); });
    rHeader->addWidget(rPrevBtn);
    rHeader->addWidget(replicasLoadBtn_);
    rLayout->addLayout(rHeader);

    replicasTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("引擎")), trText(QStringLiteral("只读")),
                    trText(QStringLiteral("主副本")), trText(QStringLiteral("队列")),
                    trText(QStringLiteral("延迟(秒)")), trText(QStringLiteral("活跃/总副本")),
                    trText(QStringLiteral("总段数"))},
        QVector<int>{95, 120, 145, 56, 62, 60, 74, 88, 70}, QStringLiteral("clickHouseReplicasTable"), repCard);
    replicasTable_->setMinimumHeight(145);
    rLayout->addWidget(replicasTable_);
    pageLayout->addWidget(repCard);

    // Card 2: system.replication_queue
    auto *rqCard = makeCard(container);
    auto *rqLayout = makeCardLayout(rqCard);
    auto *rqHeader = new QHBoxLayout();
    rqHeader->addWidget(makeSectionTitle(trText(QStringLiteral("复制队列 (system.replication_queue)")), rqCard));
    rqHeader->addStretch(1);
    replQueueDbInput_ = new TextInput(rqCard);
    replQueueDbInput_->setPlaceholderText(trText(QStringLiteral("数据库")));
    replQueueDbInput_->setMaximumWidth(120);
    replQueueTableInput_ = new TextInput(rqCard);
    replQueueTableInput_->setPlaceholderText(trText(QStringLiteral("表名")));
    replQueueTableInput_->setMaximumWidth(120);
    replQueueLoadBtn_ = new PushButton(trText(QStringLiteral("刷新队列")), rqCard);
    connect(replQueueLoadBtn_, &PushButton::clicked, this, [this] { onLoadReplicationQueue(); });
    rqHeader->addWidget(replQueueDbInput_);
    rqHeader->addWidget(replQueueTableInput_);
    rqHeader->addWidget(replQueueLoadBtn_);
    rqLayout->addLayout(rqHeader);

    replQueueTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("类型")), trText(QStringLiteral("目标段")),
                    trText(QStringLiteral("重试次数")), trText(QStringLiteral("异常")),
                    trText(QStringLiteral("推迟原因"))},
        QVector<int>{90, 110, 95, 120, 70, 160, 140}, QStringLiteral("clickHouseReplQueueTable"), rqCard);
    replQueueTable_->setMinimumHeight(130);
    rqLayout->addWidget(replQueueTable_);
    pageLayout->addWidget(rqCard);

    // Card 3: system.clusters
    auto *clCard = makeCard(container);
    auto *cLayout = makeCardLayout(clCard);
    auto *cHeader = new QHBoxLayout();
    cHeader->addWidget(makeSectionTitle(trText(QStringLiteral("集群拓扑 (system.clusters)")), clCard));
    cHeader->addStretch(1);
    clusterFilterInput_ = new TextInput(clCard);
    clusterFilterInput_->setPlaceholderText(trText(QStringLiteral("集群名过滤")));
    clusterFilterInput_->setMaximumWidth(150);
    clustersLoadBtn_ = new PushButton(trText(QStringLiteral("刷新集群")), clCard);
    connect(clustersLoadBtn_, &PushButton::clicked, this, [this] { onLoadClusters(); });
    cHeader->addWidget(clusterFilterInput_);
    cHeader->addWidget(clustersLoadBtn_);
    cLayout->addLayout(cHeader);

    clustersTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("集群")), trText(QStringLiteral("分片")),
                    trText(QStringLiteral("副本")), trText(QStringLiteral("主机名")),
                    trText(QStringLiteral("地址")), trText(QStringLiteral("端口")),
                    trText(QStringLiteral("本机")), trText(QStringLiteral("错误数"))},
        QVector<int>{130, 56, 56, 150, 120, 64, 56, 70}, QStringLiteral("clickHouseClustersTable"), clCard);
    clustersTable_->setMinimumHeight(130);
    cLayout->addWidget(clustersTable_);
    pageLayout->addWidget(clCard);

    // Card 4: system.disks
    auto *dkCard = makeCard(container);
    auto *dLayout = makeCardLayout(dkCard);
    auto *dHeader = new QHBoxLayout();
    dHeader->addWidget(makeSectionTitle(trText(QStringLiteral("磁盘空间 (system.disks)")), dkCard));
    dHeader->addStretch(1);
    disksLoadBtn_ = new PushButton(trText(QStringLiteral("刷新磁盘")), dkCard);
    connect(disksLoadBtn_, &PushButton::clicked, this, [this] { onLoadDisks(); });
    dHeader->addWidget(disksLoadBtn_);
    dLayout->addLayout(dHeader);

    disksTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("磁盘名")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("可用空间")), trText(QStringLiteral("总空间")),
                    trText(QStringLiteral("未预留")), trText(QStringLiteral("只读")),
                    trText(QStringLiteral("路径"))},
        QVector<int>{100, 80, 100, 100, 100, 56, 200}, QStringLiteral("clickHouseDisksTable"), dkCard);
    disksTable_->setMinimumHeight(120);
    dLayout->addWidget(disksTable_);
    pageLayout->addWidget(dkCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ClickHouseToolsDialog::buildQueriesAndProcessesPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: system.query_log
    auto *qlCard = makeCard(container);
    auto *qLayout = makeCardLayout(qlCard);
    auto *qHeader = new QHBoxLayout();
    qHeader->addWidget(makeSectionTitle(trText(QStringLiteral("慢查询 Top SQL (system.query_log)")), qlCard));
    qHeader->addStretch(1);
    auto *qPrevBtn = new PushButton(trText(QStringLiteral("预览 SQL")), qlCard);
    qPrevBtn->setObjectName(QStringLiteral("clickHousePreviewQueryLogBtn"));
    connect(qPrevBtn, &PushButton::clicked, this, [this] { previewQueryLogSql(); });
    queryLogLoadBtn_ = new PushButton(trText(QStringLiteral("加载慢查询")), qlCard);
    queryLogLoadBtn_->setProperty("primary", true);
    connect(queryLogLoadBtn_, &PushButton::clicked, this, [this] { onLoadQueryLog(); });
    qHeader->addWidget(qPrevBtn);
    qHeader->addWidget(queryLogLoadBtn_);
    qLayout->addLayout(qHeader);

    auto *qFilter = new QHBoxLayout();
    qFilter->setSpacing(8);
    qFilter->addWidget(new QLabel(trText(QStringLiteral("排序指标")), qlCard));
    queryLogSortSelect_ = new Select(qlCard);
    queryLogSortSelect_->addItem(trText(QStringLiteral("耗时 (ms)")), QStringLiteral("duration"));
    queryLogSortSelect_->addItem(trText(QStringLiteral("内存占用")), QStringLiteral("memory"));
    queryLogSortSelect_->addItem(trText(QStringLiteral("读取字节")), QStringLiteral("read_bytes"));
    qFilter->addWidget(queryLogSortSelect_);
    qFilter->addWidget(new QLabel(trText(QStringLiteral("最小耗时(ms)")), qlCard));
    queryLogMinDurSpin_ = new DecimalInput(qlCard);
    queryLogMinDurSpin_->setRange(0.0, 3600000.0);
    queryLogMinDurSpin_->setDecimals(0);
    queryLogMinDurSpin_->setValue(0.0);
    qFilter->addWidget(queryLogMinDurSpin_);
    qFilter->addWidget(new QLabel(trText(QStringLiteral("行数上限")), qlCard));
    queryLogLimitSpin_ = new NumberInput(qlCard);
    queryLogLimitSpin_->setRange(1, 500);
    queryLogLimitSpin_->setValue(50);
    qFilter->addWidget(queryLogLimitSpin_);
    qFilter->addStretch(1);
    qLayout->addLayout(qFilter);

    queryLogTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("开始时间")), trText(QStringLiteral("用户")),
            trText(QStringLiteral("耗时(ms)")), trText(QStringLiteral("读取行")),
            trText(QStringLiteral("读取字节")), trText(QStringLiteral("内存")),
            trText(QStringLiteral("状态")), QStringLiteral("Query ID"),
            QStringLiteral("SQL")
        },
        QVector<int>{130, 80, 76, 80, 86, 82, 110, 110, 180},
        QStringLiteral("clickHouseQueryLogTable"), qlCard);
    queryLogTable_->setMinimumHeight(175);
    qLayout->addWidget(queryLogTable_);
    pageLayout->addWidget(qlCard);

    // Card 2: system.processes
    auto *prCard = makeCard(container);
    auto *pLayout = makeCardLayout(prCard);
    auto *pHeader = new QHBoxLayout();
    pHeader->addWidget(makeSectionTitle(trText(QStringLiteral("实时查询进程 (system.processes)")), prCard));
    pHeader->addStretch(1);
    procLimitSpin_ = new NumberInput(prCard);
    procLimitSpin_->setRange(1, 500);
    procLimitSpin_->setValue(100);
    pHeader->addWidget(procLimitSpin_);
    processesLoadBtn_ = new PushButton(trText(QStringLiteral("刷新进程")), prCard);
    processesLoadBtn_->setProperty("primary", true);
    connect(processesLoadBtn_, &PushButton::clicked, this, [this] { onLoadProcesses(); });
    pHeader->addWidget(processesLoadBtn_);
    pLayout->addLayout(pHeader);

    processesTable_ = makeStyledTable(
        QStringList{
            QStringLiteral("Query ID"), trText(QStringLiteral("用户")),
            trText(QStringLiteral("客户端地址")), trText(QStringLiteral("耗时(秒)")),
            trText(QStringLiteral("读取行")), trText(QStringLiteral("读取字节")),
            trText(QStringLiteral("内存")), trText(QStringLiteral("峰值内存")),
            trText(QStringLiteral("已取消")), QStringLiteral("SQL")
        },
        QVector<int>{120, 76, 115, 72, 76, 82, 80, 82, 58, 170},
        QStringLiteral("clickHouseProcessesTable"), prCard);
    processesTable_->setMinimumHeight(155);
    connect(processesTable_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) {
                if (row < 0 || row >= int(processEntries_.size()))
                    return;
                killQueryIdInput_->setText(processEntries_.at(row).queryId);
            });
    pLayout->addWidget(processesTable_);
    pageLayout->addWidget(prCard);

    // Card 3: KILL QUERY
    auto *kqCard = makeCard(container);
    auto *kLayout = makeCardLayout(kqCard, trText(QStringLiteral("查杀运行中查询 (KILL QUERY)")));
    auto *kForm = new QFormLayout();
    kForm->setSpacing(10);
    killQueryIdInput_ = new TextInput(kqCard);
    killQueryIdInput_->setPlaceholderText(trText(QStringLiteral("输入或点击上方进程行填入 query_id")));
    killQuerySyncCheck_ = new CheckBox(trText(QStringLiteral("附加 SYNC 等待查询完全终止")), kqCard);
    killQuerySyncCheck_->setChecked(false);
    kForm->addRow(QStringLiteral("Query ID"), killQueryIdInput_);
    kForm->addRow(QString{}, killQuerySyncCheck_);
    kLayout->addLayout(kForm);

    auto *kBtns = new QHBoxLayout();
    auto *kqPrev = new PushButton(trText(QStringLiteral("预览 SQL")), kqCard);
    kqPrev->setObjectName(QStringLiteral("clickHousePreviewKillQueryBtn"));
    connect(kqPrev, &PushButton::clicked, this, [this] { previewKillQuerySql(); });
    killQueryExecBtn_ = new PushButton(trText(QStringLiteral("查杀查询")), kqCard);
    killQueryExecBtn_->setProperty("primary", true);
    connect(killQueryExecBtn_, &PushButton::clicked, this, [this] { onExecuteKillQuery(); });
    kBtns->addWidget(kqPrev);
    kBtns->addWidget(killQueryExecBtn_);
    kBtns->addStretch(1);
    kLayout->addLayout(kBtns);
    pageLayout->addWidget(kqCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *ClickHouseToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与 SQL 预览")), card);
    applyRelativeFont(title, 0, true);
    header->addWidget(title);
    header->addStretch(1);

    auto *copyBtn = new PushButton(trText(QStringLiteral("复制")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    auto *clearBtn = new PushButton(trText(QStringLiteral("清空")), card);
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("clickHouseConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *ClickHouseToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("clickHouseStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = new PushButton(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    closeBtn_ = new PushButton(trText(QStringLiteral("关闭")), bar);
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(closeBtn_);
    return bar;
}

void ClickHouseToolsDialog::refreshThemeStyles() {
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

void ClickHouseToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int ClickHouseToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString ClickHouseToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void ClickHouseToolsDialog::setPartitionFormValues(const QString &database, const QString &table,
                                                   const QString &partitionId, bool final) {
    if (partOpDbInput_) partOpDbInput_->setText(database);
    if (partOpTableInput_) partOpTableInput_->setText(table);
    if (partOpIdInput_) partOpIdInput_->setText(partitionId);
    if (partOptimizeFinalCheck_) partOptimizeFinalCheck_->setChecked(final);
}

void ClickHouseToolsDialog::setKillMutationFormValues(const QString &database, const QString &table,
                                                      const QString &mutationId) {
    if (killMutDbInput_) killMutDbInput_->setText(database);
    if (killMutTableInput_) killMutTableInput_->setText(table);
    if (killMutIdInput_) killMutIdInput_->setText(mutationId);
}

void ClickHouseToolsDialog::setKillQueryFormValues(const QString &queryId, bool sync) {
    if (killQueryIdInput_) killQueryIdInput_->setText(queryId);
    if (killQuerySyncCheck_) killQuerySyncCheck_->setChecked(sync);
}

void ClickHouseToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void ClickHouseToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void ClickHouseToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void ClickHouseToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const buttons[] = {
        refreshStatusBtn_, partsLoadBtn_, partOptimizeBtn_, partDetachBtn_,
        partAttachBtn_, partDropBtn_, mergesLoadBtn_, mutationsLoadBtn_,
        killMutExecBtn_, replicasLoadBtn_, replQueueLoadBtn_, clustersLoadBtn_,
        disksLoadBtn_, queryLogLoadBtn_, processesLoadBtn_, killQueryExecBtn_
    };
    for (PushButton *btn : buttons) {
        if (btn)
            btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void ClickHouseToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void ClickHouseToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<ClickHouseToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<ClickHouseToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (self.isNull())
                        return;
                    self->appendConsole(trText(QStringLiteral("任务异常：%1")).arg(err));
                    self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                    self->setStatusMessage(err, QStringLiteral("danger"));
                    self->setBusy(false);
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull())
                        return;
                    const QString err = trText(QStringLiteral("任务执行发生未知异常"));
                    self->appendConsole(err);
                    self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                    self->setStatusMessage(err, QStringLiteral("danger"));
                    self->setBusy(false);
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void ClickHouseToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void ClickHouseToolsDialog::previewSqlText(const QString &comment,
                                           const QString &sql,
                                           const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

void ClickHouseToolsDialog::runSqlAction(const QString &taskLabel,
                                         const QString &sql,
                                         const QString &okBadge) {
    appendConsole(trText(QStringLiteral("-- 执行 SQL\n%1")).arg(sql));
    const ConnectionProfile profile = profile_;
    startWorker(taskLabel, [profile, sql, okBadge](const Cancellation &cancel,
                                                   QPointer<ClickHouseToolsDialog> self) {
        if (cancel && cancel->load()) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull())
                        return;
                    self->finishWorkerWithError(trText(QStringLiteral("操作已取消")));
                }, Qt::QueuedConnection);
            }
            return;
        }
        const QueryResult res = executeClickHouseDbaSql(profile, sql, cancel);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, okBadge] {
            if (self.isNull())
                return;
            const QString summary = formatQueryResultSummary(res);
            self->appendConsole(summary);
            if (!res.error.isEmpty() || res.cancelled) {
                self->setHeaderBadge(res.cancelled
                                         ? trText(QStringLiteral("已取消"))
                                         : trText(QStringLiteral("失败")),
                                     QStringLiteral("danger"));
                self->setStatusMessage(summary, QStringLiteral("danger"));
            } else {
                self->setHeaderBadge(okBadge, QStringLiteral("success"));
                self->setStatusMessage(summary);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void ClickHouseToolsDialog::runFetchSql(const QString &taskLabel,
                                        const QString &sqlComment,
                                        const QString &sql,
                                        int maxRows,
                                        std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile profile = profile_;
    startWorker(taskLabel, [profile, sql, maxRows, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel,
                               QPointer<ClickHouseToolsDialog> self) mutable {
        if (cancel && cancel->load()) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull())
                        return;
                    self->finishWorkerWithError(trText(QStringLiteral("操作已取消")));
                }, Qt::QueuedConnection);
            }
            return;
        }
        const QueryLimits limits{maxRows, 4 * 1024 * 1024, 32768};
        const QueryResult res = executeClickHouseDbaSql(profile, sql, cancel, limits);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)] {
            if (self.isNull())
                return;
            if (!res.error.isEmpty() || res.cancelled) {
                const QString summary = formatQueryResultSummary(res);
                self->appendConsole(summary);
                self->setHeaderBadge(res.cancelled
                                         ? trText(QStringLiteral("已取消"))
                                         : trText(QStringLiteral("失败")),
                                     QStringLiteral("danger"));
                self->setStatusMessage(summary, QStringLiteral("danger"));
            } else {
                onSuccess(res);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

QString ClickHouseToolsDialog::buildSelectedPartitionActionSql(const QString &action) const {
    const QString db = partOpDbInput_ ? partOpDbInput_->text() : QString{};
    const QString tbl = partOpTableInput_ ? partOpTableInput_->text() : QString{};
    const QString pid = partOpIdInput_ ? partOpIdInput_->text() : QString{};
    if (action == QLatin1String("optimize")) {
        const bool isFinal = partOptimizeFinalCheck_ && partOptimizeFinalCheck_->isChecked();
        return buildClickHouseOptimizePartitionSql(db, tbl, pid, isFinal);
    }
    if (action == QLatin1String("detach"))
        return buildClickHouseDetachPartitionSql(db, tbl, pid);
    if (action == QLatin1String("attach"))
        return buildClickHouseAttachPartitionSql(db, tbl, pid);
    if (action == QLatin1String("drop"))
        return buildClickHouseDropPartitionSql(db, tbl, pid);
    throw std::runtime_error(trText(QStringLiteral("未知的分区操作类型")).toStdString());
}

void ClickHouseToolsDialog::previewPartsSummarySql() {
    try {
        previewSqlText(QStringLiteral("Parts Summary"),
                       buildClickHousePartsSummarySql(partsDbInput_->text(), partsTableInput_->text(), partsLimitSpin_->value()),
                       trText(QStringLiteral("已生成分区概览查询 SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::previewPartitionActionSql(const QString &action) {
    try {
        previewSqlText(QStringLiteral("Partition Action"), buildSelectedPartitionActionSql(action),
                       trText(QStringLiteral("已生成分区操作 SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::previewKillMutationSql() {
    try {
        previewSqlText(QStringLiteral("KILL MUTATION"),
                       buildClickHouseKillMutationSql(killMutDbInput_->text(), killMutTableInput_->text(), killMutIdInput_->text()),
                       trText(QStringLiteral("已生成 KILL MUTATION SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::previewReplicasSql() {
    try {
        previewSqlText(QStringLiteral("Replicas Status"), buildClickHouseDbaReplicasSql(replicaDbInput_->text()),
                       trText(QStringLiteral("已生成副本健康查询 SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::previewQueryLogSql() {
    try {
        const QString sortKey = queryLogSortSelect_ ? queryLogSortSelect_->currentData().toString() : QStringLiteral("duration");
        previewSqlText(QStringLiteral("Query Log Top SQL"),
                       buildClickHouseQueryLogSql(sortKey, queryLogMinDurSpin_->value(), queryLogLimitSpin_->value()),
                       trText(QStringLiteral("已生成慢查询 Top SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::previewKillQuerySql() {
    try {
        previewSqlText(QStringLiteral("KILL QUERY"),
                       buildClickHouseDbaKillQuerySql(killQueryIdInput_->text(), killQuerySyncCheck_->isChecked()),
                       trText(QStringLiteral("已生成 KILL QUERY SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onRefreshStatus() {
    switch (currentPageIndex()) {
    case 0: onLoadPartsSummary(); break;
    case 1: onLoadMutations(); break;
    case 2: onLoadReplicas(); break;
    case 3: onLoadProcesses(); break;
    default: onLoadPartsSummary(); break;
    }
}

void ClickHouseToolsDialog::onLoadPartsSummary() {
    try {
        const QString sql = buildClickHousePartsSummarySql(partsDbInput_->text(), partsTableInput_->text(), partsLimitSpin_->value());
        runFetchSql(trText(QStringLiteral("正在读取分区与活跃段概览")), QStringLiteral("Parts Summary"), sql, 500,
                    [this](const QueryResult &res) {
                        partsEntries_ = parseClickHousePartsSummary(res);
                        populatePartsTable(partsEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条分区汇总记录")).arg(int(partsEntries_.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onExecutePartitionAction(const QString &action) {
    try {
        runSqlAction(trText(QStringLiteral("正在执行分区维护操作")), buildSelectedPartitionActionSql(action), trText(QStringLiteral("完成")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onLoadMerges() {
    try {
        const QString sql = buildClickHouseMergesSql(mergeDbInput_->text(), mergeLimitSpin_->value());
        runFetchSql(trText(QStringLiteral("正在读取活跃合并任务")), QStringLiteral("Active Merges"), sql, 500,
                    [this](const QueryResult &res) {
                        const auto items = parseClickHouseDbaMerges(res);
                        populateMergesTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条活跃合并任务")).arg(int(items.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onLoadMutations() {
    try {
        const QString sql = buildClickHouseMutationsSql(mutDbInput_->text(), mutIncompleteOnlyCheck_->isChecked(), mutLimitSpin_->value());
        runFetchSql(trText(QStringLiteral("正在读取 Mutation 状态")), QStringLiteral("Mutations"), sql, 500,
                    [this](const QueryResult &res) {
                        mutationEntries_ = parseClickHouseDbaMutations(res);
                        populateMutationsTable(mutationEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条 Mutation 记录")).arg(int(mutationEntries_.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onExecuteKillMutation() {
    try {
        const QString sql = buildClickHouseKillMutationSql(killMutDbInput_->text(), killMutTableInput_->text(), killMutIdInput_->text());
        runSqlAction(trText(QStringLiteral("正在终止 Mutation")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onLoadReplicas() {
    try {
        const QString sql = buildClickHouseDbaReplicasSql(replicaDbInput_->text());
        runFetchSql(trText(QStringLiteral("正在读取副本健康状态")), QStringLiteral("Replicas"), sql, 500,
                    [this](const QueryResult &res) {
                        const auto items = parseClickHouseDbaReplicas(res);
                        populateReplicasTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条副本状态记录")).arg(int(items.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onLoadReplicationQueue() {
    try {
        const QString sql = buildClickHouseReplicationQueueSql(replQueueDbInput_->text(), replQueueTableInput_->text());
        runFetchSql(trText(QStringLiteral("正在读取复制队列")), QStringLiteral("Replication Queue"), sql, 500,
                    [this](const QueryResult &res) {
                        const auto items = parseClickHouseReplicationQueue(res);
                        populateReplQueueTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条复制队列任务")).arg(int(items.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onLoadClusters() {
    try {
        const QString sql = buildClickHouseClustersSql(clusterFilterInput_->text());
        runFetchSql(trText(QStringLiteral("正在读取集群拓扑")), QStringLiteral("Clusters"), sql, 500,
                    [this](const QueryResult &res) {
                        const auto items = parseClickHouseClusters(res);
                        populateClustersTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个集群节点")).arg(int(items.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onLoadDisks() {
    runFetchSql(trText(QStringLiteral("正在读取磁盘空间")), QStringLiteral("Disks"), buildClickHouseDisksSql(), 200,
                [this](const QueryResult &res) {
                    const auto items = parseClickHouseDisks(res);
                    populateDisksTable(items);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 块磁盘")).arg(int(items.size())));
                });
}

void ClickHouseToolsDialog::onLoadQueryLog() {
    try {
        const QString sortKey = queryLogSortSelect_ ? queryLogSortSelect_->currentData().toString() : QStringLiteral("duration");
        const QString sql = buildClickHouseQueryLogSql(sortKey, queryLogMinDurSpin_->value(), queryLogLimitSpin_->value());
        runFetchSql(trText(QStringLiteral("正在读取慢查询日志")), QStringLiteral("Query Log"), sql, 500,
                    [this](const QueryResult &res) {
                        const auto items = parseClickHouseQueryLog(res);
                        populateQueryLogTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条慢查询记录")).arg(int(items.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::onLoadProcesses() {
    runFetchSql(trText(QStringLiteral("正在读取实时查询进程")), QStringLiteral("Processes"),
                buildClickHouseProcessesSql(procLimitSpin_->value()), 500,
                [this](const QueryResult &res) {
                    processEntries_ = parseClickHouseProcesses(res);
                    populateProcessesTable(processEntries_);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条实时查询进程")).arg(int(processEntries_.size())));
                });
}

void ClickHouseToolsDialog::onExecuteKillQuery() {
    try {
        const QString sql = buildClickHouseDbaKillQuerySql(killQueryIdInput_->text(), killQuerySyncCheck_->isChecked());
        runSqlAction(trText(QStringLiteral("正在查杀查询")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void ClickHouseToolsDialog::populatePartsTable(const QVector<ClickHousePartSummary> &items) {
    partsTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, rA, rA, rA, rA, rA, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(partsTable_, r, QStringList{it.database, it.table, it.partition, numText(it.parts), numText(it.rows),
            formatBytes(it.bytesOnDisk), formatBytes(it.uncompressedBytes), fixedText(it.compressionRatio, 2), it.minTime, it.maxTime}, aligns);
    }
    if (skewWidget_) {
        QVector<OlapPartitionHealth> healthRows;
        healthRows.reserve(int(items.size()));
        for (int r = 0; r < int(items.size()); ++r) {
            const auto &it = items.at(r);
            OlapPartitionHealth h;
            h.table = it.database.isEmpty() ? it.table : (it.database + QLatin1Char('.') + it.table);
            h.partition = it.partition;
            h.rows = it.rows;
            h.bytes = it.bytesOnDisk;
            h.partsOrTablets = int(it.parts);
            h.compactionScore = double(it.parts) / 10.0;
            healthRows.append(h);
        }
        skewWidget_->setPartitionData(healthRows);
    }
}

void ClickHouseToolsDialog::populateMergesTable(const QVector<ClickHouseMergeInfo> &items) {
    mergesTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, rA, rA, rA, rA, rA, rA, Qt::AlignCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(mergesTable_, r, QStringList{it.database, it.table, it.resultPartName, fixedText(it.elapsed, 3),
            QStringLiteral("%1%").arg(fixedText(it.progress * 100.0, 1)), numText(it.numParts), numText(it.rowsRead),
            numText(it.rowsWritten), formatBytes(it.memoryUsage), yesNoText(it.isMutation)}, aligns);
    }
}

void ClickHouseToolsDialog::populateMutationsTable(const QVector<ClickHouseMutationInfo> &items) {
    mutationsTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, Qt::AlignCenter, Qt::AlignRight | Qt::AlignVCenter, lA, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(mutationsTable_, r, QStringList{it.database, it.table, it.mutationId, yesNoText(it.isDone),
            numText(it.partsToDo), it.createTime, it.command.simplified().left(140), it.latestFailReason.simplified().left(140)}, aligns);
    }
    if (jobMonitor_) {
        QVector<OlapLoadJobEntry> jobs;
        jobs.reserve(int(items.size()));
        for (int r = 0; r < int(items.size()); ++r) {
            const auto &it = items.at(r);
            OlapLoadJobEntry j;
            j.jobId = it.mutationId;
            j.label = it.command.simplified().left(140);
            j.table = it.database.isEmpty() ? it.table : (it.database + QLatin1Char('.') + it.table);
            j.state = it.isDone ? QStringLiteral("FINISHED") : (!it.latestFailReason.isEmpty() ? QStringLiteral("FAILED") : QStringLiteral("RUNNING"));
            j.progress = it.isDone ? 100.0 : (it.partsToDo == 0 ? 95.0 : 50.0);
            j.errorMsg = it.latestFailReason;
            j.createdAt = it.createTime;
            jobs.append(j);
        }
        jobMonitor_->setJobs(jobs);
    }
}

void ClickHouseToolsDialog::populateReplicasTable(const QVector<ClickHouseReplicaInfo> &items) {
    replicasTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, Qt::AlignCenter, Qt::AlignCenter, rA, rA, Qt::AlignCenter, rA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        const QString ratio = QStringLiteral("%1/%2").arg(it.activeReplicas).arg(it.totalReplicas);
        setRowValues(replicasTable_, r, QStringList{it.database, it.table, it.engine, yesNoText(it.isReadonly),
            yesNoText(it.isLeader), numText(it.queueSize), numText(it.absoluteDelay), ratio, numText(it.totalParts)}, aligns);
    }
}

void ClickHouseToolsDialog::populateReplQueueTable(const QVector<ClickHouseReplicationQueueEntry> &items) {
    replQueueTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, lA, Qt::AlignRight | Qt::AlignVCenter, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(replQueueTable_, r, QStringList{it.database, it.table, it.type, it.newPartName, numText(it.numTries),
            it.exception.simplified().left(140), it.lastPostponeReason.simplified().left(140)}, aligns);
    }
}

void ClickHouseToolsDialog::populateClustersTable(const QVector<ClickHouseClusterNode> &items) {
    clustersTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, rA, rA, lA, lA, rA, Qt::AlignCenter, rA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(clustersTable_, r, QStringList{it.cluster, numText(it.shardNum), numText(it.replicaNum),
            it.hostName, it.hostAddress, numText(it.port), yesNoText(it.isLocal), numText(it.errorsCount)}, aligns);
    }
}

void ClickHouseToolsDialog::populateDisksTable(const QVector<ClickHouseDiskInfo> &items) {
    disksTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, Qt::AlignCenter, rA, rA, rA, Qt::AlignCenter, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(disksTable_, r, QStringList{it.name, it.type, formatBytes(it.freeSpace), formatBytes(it.totalSpace),
            formatBytes(it.unreservedSpace), yesNoText(it.isReadOnly), it.path}, aligns);
    }
}

void ClickHouseToolsDialog::populateQueryLogTable(const QVector<ClickHouseQueryLogEntry> &items) {
    queryLogTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, rA, rA, rA, rA, Qt::AlignCenter, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(queryLogTable_, r, QStringList{it.queryStartTime, it.user, numText(it.queryDurationMs),
            numText(it.readRows), formatBytes(it.readBytes), formatBytes(it.memoryUsage), it.type,
            it.queryId, it.query.simplified().left(180)}, aligns);
    }
}

void ClickHouseToolsDialog::populateProcessesTable(const QVector<ClickHouseProcessInfo> &items) {
    processesTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, rA, rA, rA, rA, rA, Qt::AlignCenter, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(processesTable_, r, QStringList{it.queryId, it.user, it.address, fixedText(it.elapsed, 3),
            numText(it.readRows), formatBytes(it.readBytes), formatBytes(it.memoryUsage),
            formatBytes(it.peakMemoryUsage), yesNoText(it.isCancelled), it.query.simplified().left(180)}, aligns);
    }
}

} // namespace quesail::ui
