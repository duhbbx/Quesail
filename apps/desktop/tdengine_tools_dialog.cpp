// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "tdengine_tools_dialog.hpp"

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
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

constexpr Qt::Alignment kRight = Qt::AlignRight | Qt::AlignVCenter;
constexpr Qt::Alignment kLeft = Qt::AlignLeft | Qt::AlignVCenter;
constexpr Qt::Alignment kCenter = Qt::AlignCenter;

QTableWidgetItem *makeTextItem(const QString &text, Qt::Alignment align = kLeft) {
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

template <typename PreviewFn, typename LoadFn>
PushButton *addSimpleCardHeader(QVBoxLayout *cardLayout, QFrame *card, const QString &title,
                                const QString &previewName, const QString &loadText,
                                bool primary, PreviewFn previewFn, LoadFn loadFn,
                                QWidget *extraFilter = nullptr) {
    auto *header = new QHBoxLayout();
    header->addWidget(makeSectionTitle(title, card));
    header->addStretch(1);
    if (extraFilter)
        header->addWidget(extraFilter);
    auto *previewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    if (!previewName.isEmpty())
        previewBtn->setObjectName(previewName);
    QObject::connect(previewBtn, &PushButton::clicked, card, previewFn);
    auto *loadBtn = new PushButton(loadText, card);
    if (primary)
        loadBtn->setProperty("primary", true);
    QObject::connect(loadBtn, &PushButton::clicked, card, loadFn);
    header->addWidget(previewBtn);
    header->addWidget(loadBtn);
    cardLayout->addLayout(header);
    return loadBtn;
}

TextInput *makeInput(QWidget *parent, const QString &placeholder, const QString &text = {}, const QString &name = {}) {
    auto *edit = new TextInput(parent);
    if (!name.isEmpty())
        edit->setObjectName(name);
    edit->setPlaceholderText(placeholder);
    if (!text.isEmpty())
        edit->setText(text);
    return edit;
}

template <typename Fn>
PushButton *makeButton(QWidget *parent, const QString &text, Fn fn, bool primary = false, const QString &name = {}) {
    auto *btn = new PushButton(text, parent);
    if (!name.isEmpty())
        btn->setObjectName(name);
    if (primary)
        btn->setProperty("primary", true);
    QObject::connect(btn, &PushButton::clicked, parent, fn);
    return btn;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        table->setItem(row, c, makeTextItem(values.at(c), (c < int(aligns.size())) ? aligns.at(c) : kLeft));
    }
}

QString numText(qint64 value) { return QString::number(value); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("root") : profile.user.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("-") : profile.database.trimmed();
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

void repolishWidget(QWidget *widget) {
    if (!widget)
        return;
    if (auto *st = widget->style()) {
        st->unpolish(widget);
        st->polish(widget);
    }
    widget->update();
}

} // namespace

TdengineToolsDialog::TdengineToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("tdengineToolsDialog"));
    setWindowTitle(trText(QStringLiteral("TDengine DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

TdengineToolsDialog::~TdengineToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void TdengineToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("tdengineSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("集群节点与 Vnode")),
        trText(QStringLiteral("超级表与子表统计")),
        trText(QStringLiteral("TTL、保留策略与压缩")),
        trText(QStringLiteral("实时查询、订阅与流计算"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("tdenginePages"));
    pages_->addWidget(buildClusterNodesPage());
    pages_->addWidget(buildSchemaStatsPage());
    pages_->addWidget(buildRetentionPage());
    pages_->addWidget(buildQueriesAndToolsPage());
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

QFrame *TdengineToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *TdengineToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *TdengineToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *TdengineToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("TDengine DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(QStringLiteral("TDengine"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("tdengineEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("tdengineStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("tdengineRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *TdengineToolsDialog::buildClusterNodesPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *dnodeCard = makeCard(container);
    auto *dLayout = makeCardLayout(dnodeCard);
    dnodeLoadBtn_ = addSimpleCardHeader(
        dLayout, dnodeCard, trText(QStringLiteral("数据节点 (SHOW DNODES)")),
        QStringLiteral("tdenginePreviewDnodesBtn"), trText(QStringLiteral("刷新 DNODES")), true,
        [this] { previewDnodesSql(); }, [this] { onLoadDnodes(); });
    dnodeTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("节点地址")), trText(QStringLiteral("Vnode 数")),
                    trText(QStringLiteral("支持 Vnode")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("创建时间")), trText(QStringLiteral("重启时间")), trText(QStringLiteral("备注"))},
        QVector<int>{56, 175, 78, 86, 80, 145, 145, 100}, QStringLiteral("tdengineDnodeTable"), dnodeCard);
    dnodeTable_->setMinimumHeight(130);
    dLayout->addWidget(dnodeTable_);
    pageLayout->addWidget(dnodeCard);

    auto *mnodeCard = makeCard(container);
    auto *mLayout = makeCardLayout(mnodeCard);
    mnodeLoadBtn_ = addSimpleCardHeader(
        mLayout, mnodeCard, trText(QStringLiteral("管理节点 (SHOW MNODES)")),
        QString{}, trText(QStringLiteral("刷新 MNODES")), false,
        [this] {
            previewSqlText(trText(QStringLiteral("查询管理节点")), buildTdengineDbaShowMnodesSql(),
                           trText(QStringLiteral("已生成 SHOW MNODES SQL 预览")));
        },
        [this] { onLoadMnodes(); });
    mnodeTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("节点地址")), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("创建时间")),
                    trText(QStringLiteral("角色变更时间")), trText(QStringLiteral("备注"))},
        QVector<int>{56, 180, 88, 80, 150, 150, 100}, QStringLiteral("tdengineMnodeTable"), mnodeCard);
    mnodeTable_->setMinimumHeight(115);
    mLayout->addWidget(mnodeTable_);
    pageLayout->addWidget(mnodeCard);

    auto *vgCard = makeCard(container);
    auto *vLayout = makeCardLayout(vgCard);
    vgroupDbInput_ = new TextInput(vgCard);
    vgroupDbInput_->setObjectName(QStringLiteral("tdengineVgroupDbInput"));
    vgroupDbInput_->setPlaceholderText(trText(QStringLiteral("可选：数据库名")));
    vgroupDbInput_->setText(profile_.database);
    vgroupDbInput_->setMaximumWidth(160);
    vgroupLoadBtn_ = addSimpleCardHeader(
        vLayout, vgCard, trText(QStringLiteral("虚拟组分布 (SHOW VGROUPS)")),
        QString{}, trText(QStringLiteral("刷新 VGROUPS")), false,
        [this] {
            try {
                previewSqlText(trText(QStringLiteral("查询虚拟组")),
                               buildTdengineDbaShowVgroupsSql(vgroupDbInput_->text()),
                               trText(QStringLiteral("已生成 SHOW VGROUPS SQL 预览")));
            } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
        },
        [this] { onLoadVgroups(); }, vgroupDbInput_);
    vgroupTable_ = makeStyledTable(
        QStringList{QStringLiteral("Vgroup ID"), trText(QStringLiteral("数据库")), trText(QStringLiteral("表数量")),
                    QStringLiteral("V1"), QStringLiteral("V2"), QStringLiteral("V3"),
                    trText(QStringLiteral("缓存大小")), trText(QStringLiteral("备注"))},
        QVector<int>{82, 120, 74, 110, 110, 110, 82, 100}, QStringLiteral("tdengineVgroupTable"), vgCard);
    vgroupTable_->setMinimumHeight(130);
    vLayout->addWidget(vgroupTable_);
    pageLayout->addWidget(vgCard);

    auto *qnodeCard = makeCard(container);
    auto *qLayout = makeCardLayout(qnodeCard);
    qnodeLoadBtn_ = addSimpleCardHeader(
        qLayout, qnodeCard, trText(QStringLiteral("查询节点 (SHOW QNODES)")),
        QString{}, trText(QStringLiteral("刷新 QNODES")), false,
        [this] {
            previewSqlText(trText(QStringLiteral("查询计算节点")), buildTdengineDbaShowQnodesSql(),
                           trText(QStringLiteral("已生成 SHOW QNODES SQL 预览")));
        },
        [this] { onLoadQnodes(); });
    qnodeTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("节点地址")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("创建时间")), trText(QStringLiteral("备注"))},
        QVector<int>{56, 200, 90, 160, 120}, QStringLiteral("tdengineQnodeTable"), qnodeCard);
    qnodeTable_->setMinimumHeight(110);
    qLayout->addWidget(qnodeTable_);
    pageLayout->addWidget(qnodeCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TdengineToolsDialog::buildSchemaStatsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *stCard = makeCard(container);
    auto *stLayout = makeCardLayout(stCard, trText(QStringLiteral("超级表统计 (SHOW STABLES / INS_STABLES)")));
    auto *stFilter = new QHBoxLayout();
    stFilter->setSpacing(8);
    stableDbInput_ = makeInput(stCard, trText(QStringLiteral("数据库过滤")), profile_.database);
    stableNameInput_ = makeInput(stCard, trText(QStringLiteral("超级表 LIKE（如 sensor%）")));
    stableLimitSpin_ = new NumberInput(stCard);
    stableLimitSpin_->setRange(1, 500);
    stableLimitSpin_->setValue(200);
    showStablesBtn_ = makeButton(stCard, QStringLiteral("SHOW STABLES"), [this] { onLoadShowStables(); });
    insStablesBtn_ = makeButton(stCard, trText(QStringLiteral("查询统计")), [this] { onLoadInsStables(); }, true);
    stFilter->addWidget(new QLabel(trText(QStringLiteral("数据库")), stCard));
    stFilter->addWidget(stableDbInput_, 1);
    stFilter->addWidget(new QLabel(trText(QStringLiteral("表名")), stCard));
    stFilter->addWidget(stableNameInput_, 1);
    stFilter->addWidget(new QLabel(trText(QStringLiteral("上限")), stCard));
    stFilter->addWidget(stableLimitSpin_);
    stFilter->addWidget(makeButton(stCard, trText(QStringLiteral("预览 SQL")), [this] { onPreviewInsStablesSql(); }));
    stFilter->addWidget(showStablesBtn_);
    stFilter->addWidget(insStablesBtn_);
    stLayout->addLayout(stFilter);
    stableTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("超级表")), trText(QStringLiteral("列数")),
                    trText(QStringLiteral("标签数")), trText(QStringLiteral("子表数")), trText(QStringLiteral("创建时间")), trText(QStringLiteral("备注"))},
        QVector<int>{120, 150, 62, 62, 72, 150, 120}, QStringLiteral("tdengineStableTable"), stCard);
    stableTable_->setMinimumHeight(140);
    stLayout->addWidget(stableTable_);
    pageLayout->addWidget(stCard);

    auto *subCard = makeCard(container);
    auto *subLayout = makeCardLayout(subCard, trText(QStringLiteral("子表分布 (INS_TABLES)")));
    auto *subFilter = new QHBoxLayout();
    subFilter->setSpacing(8);
    subtableDbInput_ = makeInput(subCard, trText(QStringLiteral("数据库过滤")), profile_.database);
    subtableStableInput_ = makeInput(subCard, trText(QStringLiteral("所属超级表")));
    subtableNameInput_ = makeInput(subCard, trText(QStringLiteral("子表 LIKE")));
    subtableLimitSpin_ = new NumberInput(subCard);
    subtableLimitSpin_->setRange(1, 500);
    subtableLimitSpin_->setValue(200);
    insTablesBtn_ = makeButton(subCard, trText(QStringLiteral("查询子表")), [this] { onLoadInsTables(); }, true);
    subFilter->addWidget(subtableDbInput_, 1);
    subFilter->addWidget(subtableStableInput_, 1);
    subFilter->addWidget(subtableNameInput_, 1);
    subFilter->addWidget(subtableLimitSpin_);
    subFilter->addWidget(makeButton(subCard, trText(QStringLiteral("预览 SQL")), [this] { onPreviewInsTablesSql(); }));
    subFilter->addWidget(insTablesBtn_);
    subLayout->addLayout(subFilter);

    subtableTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("子表名")),
                    trText(QStringLiteral("超级表")), trText(QStringLiteral("类型")),
                    QStringLiteral("Vgroup ID"), QStringLiteral("TTL"),
                    trText(QStringLiteral("创建时间")), trText(QStringLiteral("备注"))},
        QVector<int>{105, 130, 115, 90, 76, 62, 145, 90}, QStringLiteral("tdengineSubtableTable"), subCard);
    subtableTable_->setMinimumHeight(140);
    subLayout->addWidget(subtableTable_);
    pageLayout->addWidget(subCard);

    // Databases stat card
    auto *dbCard = makeCard(container);
    auto *dbLayout = makeCardLayout(dbCard, trText(QStringLiteral("数据库汇总统计 (INS_DATABASES)")));
    auto *dbFilter = new QHBoxLayout();
    dbFilter->setSpacing(8);
    dbStatFilterInput_ = new TextInput(dbCard);
    dbStatFilterInput_->setPlaceholderText(trText(QStringLiteral("数据库 LIKE")));
    dbStatLimitSpin_ = new NumberInput(dbCard);
    dbStatLimitSpin_->setRange(1, 500);
    dbStatLimitSpin_->setValue(200);
    auto *dbPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), dbCard);
    connect(dbPreviewBtn, &PushButton::clicked, this, [this] { onPreviewInsDatabasesSql(); });
    insDatabasesBtn_ = new PushButton(trText(QStringLiteral("刷新统计")), dbCard);
    connect(insDatabasesBtn_, &PushButton::clicked, this, [this] { onLoadInsDatabases(); });
    dbFilter->addWidget(new QLabel(trText(QStringLiteral("过滤")), dbCard));
    dbFilter->addWidget(dbStatFilterInput_, 1);
    dbFilter->addWidget(new QLabel(trText(QStringLiteral("上限")), dbCard));
    dbFilter->addWidget(dbStatLimitSpin_);
    dbFilter->addWidget(dbPreviewBtn);
    dbFilter->addWidget(insDatabasesBtn_);
    dbLayout->addLayout(dbFilter);

    dbStatTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("表数量")),
                    QStringLiteral("Vgroups"), trText(QStringLiteral("副本")),
                    QStringLiteral("Duration"), QStringLiteral("Keep"),
                    QStringLiteral("COMP"), trText(QStringLiteral("精度")),
                    trText(QStringLiteral("状态")), QStringLiteral("WAL")},
        QVector<int>{120, 70, 68, 52, 82, 100, 56, 56, 76, 62}, QStringLiteral("tdengineDbStatTable"), dbCard);
    dbStatTable_->setMinimumHeight(130);
    dbLayout->addWidget(dbStatTable_);
    pageLayout->addWidget(dbCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TdengineToolsDialog::buildRetentionPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *listCard = makeCard(container);
    auto *lLayout = makeCardLayout(listCard);
    dbRefreshBtn_ = addSimpleCardHeader(
        lLayout, listCard, trText(QStringLiteral("数据库列表与保留参数 (SHOW DATABASES)")),
        QString{}, trText(QStringLiteral("刷新数据库")), true,
        [this] {
            previewSqlText(trText(QStringLiteral("查询数据库参数")), buildTdengineDbaShowDatabasesSql(),
                           trText(QStringLiteral("已生成 SHOW DATABASES SQL 预览")));
        },
        [this] { onLoadDatabases(); });

    dbRetentionTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("表数")),
                    QStringLiteral("Vgroups"), trText(QStringLiteral("副本")),
                    QStringLiteral("Keep"), QStringLiteral("Duration"),
                    QStringLiteral("COMP"), QStringLiteral("Buffer(MB)"),
                    QStringLiteral("CacheModel"), trText(QStringLiteral("状态"))},
        QVector<int>{120, 62, 66, 52, 108, 80, 56, 86, 94, 72}, QStringLiteral("tdengineDbRetentionTable"), listCard);
    dbRetentionTable_->setMinimumHeight(150);
    connect(dbRetentionTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = dbRetentionTable_->currentRow();
        if (row >= 0 && row < int(dbRetentionEntries_.size())) {
            const auto &db = dbRetentionEntries_.at(row);
            alterDbNameInput_->setText(db.name);
            if (!db.keep.isEmpty())
                alterKeepInput_->setText(db.keep);
            if (!db.duration.isEmpty())
                alterDurationInput_->setText(db.duration);
        }
    });
    lLayout->addWidget(dbRetentionTable_);
    pageLayout->addWidget(listCard);

    // ALTER DATABASE card
    auto *alterCard = makeCard(container);
    auto *aLayout = makeCardLayout(alterCard, trText(QStringLiteral("修改 TTL、保留策略与压缩 (ALTER DATABASE)")));
    auto *form = new QFormLayout();
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(10);

    alterDbNameInput_ = new TextInput(alterCard);
    alterDbNameInput_->setObjectName(QStringLiteral("tdengineAlterDbInput"));
    alterDbNameInput_->setText(profile_.database);
    alterDbNameInput_->setPlaceholderText(trText(QStringLiteral("目标数据库名称")));
    form->addRow(trText(QStringLiteral("数据库名称")), alterDbNameInput_);

    alterKeepInput_ = new TextInput(alterCard);
    alterKeepInput_->setObjectName(QStringLiteral("tdengineAlterKeepInput"));
    alterKeepInput_->setPlaceholderText(trText(QStringLiteral("如 365、365d 或 30d,90d,365d（留空不改）")));
    form->addRow(QStringLiteral("KEEP"), alterKeepInput_);

    alterDurationInput_ = new TextInput(alterCard);
    alterDurationInput_->setObjectName(QStringLiteral("tdengineAlterDurationInput"));
    alterDurationInput_->setPlaceholderText(trText(QStringLiteral("如 10d、12h、30m（留空不改）")));
    form->addRow(QStringLiteral("DURATION"), alterDurationInput_);

    auto *numRow = new QHBoxLayout();
    numRow->setSpacing(10);
    alterCompSelect_ = new Select(alterCard);
    alterCompSelect_->setObjectName(QStringLiteral("tdengineAlterCompSelect"));
    alterCompSelect_->addItem(trText(QStringLiteral("不修改")), -1);
    alterCompSelect_->addItem(trText(QStringLiteral("0 - 无压缩")), 0);
    alterCompSelect_->addItem(trText(QStringLiteral("1 - 一阶段压缩")), 1);
    alterCompSelect_->addItem(trText(QStringLiteral("2 - 两阶段高压缩")), 2);

    alterBufferSpin_ = new NumberInput(alterCard);
    alterBufferSpin_->setRange(-1, 16384);
    alterBufferSpin_->setValue(-1);
    alterBufferSpin_->setSpecialValueText(trText(QStringLiteral("不修改")));

    alterReplicaSelect_ = new Select(alterCard);
    alterReplicaSelect_->addItem(trText(QStringLiteral("不修改")), -1);
    alterReplicaSelect_->addItem(QStringLiteral("1"), 1);
    alterReplicaSelect_->addItem(QStringLiteral("3"), 3);

    alterCacheModelSelect_ = new Select(alterCard);
    alterCacheModelSelect_->addItem(trText(QStringLiteral("不修改")), QString{});
    alterCacheModelSelect_->addItem(QStringLiteral("none"), QStringLiteral("none"));
    alterCacheModelSelect_->addItem(QStringLiteral("last_row"), QStringLiteral("last_row"));
    alterCacheModelSelect_->addItem(QStringLiteral("last_value"), QStringLiteral("last_value"));
    alterCacheModelSelect_->addItem(QStringLiteral("both"), QStringLiteral("both"));

    numRow->addWidget(new QLabel(QStringLiteral("COMP"), alterCard));
    numRow->addWidget(alterCompSelect_, 1);
    numRow->addWidget(new QLabel(QStringLiteral("BUFFER"), alterCard));
    numRow->addWidget(alterBufferSpin_);
    numRow->addWidget(new QLabel(QStringLiteral("REPLICA"), alterCard));
    numRow->addWidget(alterReplicaSelect_);
    numRow->addWidget(new QLabel(QStringLiteral("CACHEMODEL"), alterCard));
    numRow->addWidget(alterCacheModelSelect_);
    form->addRow(trText(QStringLiteral("高级参数")), numRow);
    aLayout->addLayout(form);

    auto *aBtnRow = new QHBoxLayout();
    aBtnRow->addStretch(1);
    alterPreviewBtn_ = new PushButton(trText(QStringLiteral("预览 ALTER SQL")), alterCard);
    alterPreviewBtn_->setObjectName(QStringLiteral("tdenginePreviewAlterDbBtn"));
    connect(alterPreviewBtn_, &PushButton::clicked, this, [this] { previewAlterDatabaseSql(); });
    alterApplyBtn_ = new PushButton(trText(QStringLiteral("执行 ALTER DATABASE")), alterCard);
    alterApplyBtn_->setProperty("primary", true);
    connect(alterApplyBtn_, &PushButton::clicked, this, [this] { onApplyAlterDatabase(); });
    aBtnRow->addWidget(alterPreviewBtn_);
    aBtnRow->addWidget(alterApplyBtn_);
    aLayout->addLayout(aBtnRow);
    pageLayout->addWidget(alterCard);

    // FLUSH DATABASE card
    auto *flushCard = makeCard(container);
    auto *fLayout = makeCardLayout(flushCard, trText(QStringLiteral("手动刷盘 (FLUSH DATABASE)")));
    auto *fHint = new QLabel(
        trText(QStringLiteral("将上方目标数据库的内存缓冲数据立即持久化落盘，适合维护或备份前执行。")),
        flushCard);
    fHint->setProperty("muted", true);
    fHint->setWordWrap(true);
    fLayout->addWidget(fHint);
    auto *fBtnRow = new QHBoxLayout();
    fBtnRow->addStretch(1);
    flushPreviewBtn_ = new PushButton(trText(QStringLiteral("预览 FLUSH SQL")), flushCard);
    flushPreviewBtn_->setObjectName(QStringLiteral("tdenginePreviewFlushDbBtn"));
    connect(flushPreviewBtn_, &PushButton::clicked, this, [this] { previewFlushDatabaseSql(); });
    flushApplyBtn_ = new PushButton(trText(QStringLiteral("执行 FLUSH DATABASE")), flushCard);
    connect(flushApplyBtn_, &PushButton::clicked, this, [this] { onApplyFlushDatabase(); });
    fBtnRow->addWidget(flushPreviewBtn_);
    fBtnRow->addWidget(flushApplyBtn_);
    fLayout->addLayout(fBtnRow);
    pageLayout->addWidget(flushCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TdengineToolsDialog::buildQueriesAndToolsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *qCard = makeCard(container);
    auto *qLayout = makeCardLayout(qCard);
    queryLoadBtn_ = addSimpleCardHeader(
        qLayout, qCard, trText(QStringLiteral("实时查询 (SHOW QUERIES / KILL QUERY)")),
        QString{}, trText(QStringLiteral("刷新查询")), true,
        [this] {
            previewSqlText(trText(QStringLiteral("查询实时任务")), buildTdengineDbaShowQueriesSql(),
                           trText(QStringLiteral("已生成 SHOW QUERIES SQL 预览")));
        },
        [this] { onLoadQueries(); });

    queryTable_ = makeStyledTable(
        QStringList{QStringLiteral("Query ID"), trText(QStringLiteral("客户端")),
                    trText(QStringLiteral("用户")), trText(QStringLiteral("节点")),
                    trText(QStringLiteral("耗时")), trText(QStringLiteral("状态")),
                    QStringLiteral("SQL")},
        QVector<int>{130, 128, 72, 52, 74, 72, 220}, QStringLiteral("tdengineQueryTable"), qCard);
    queryTable_->setMinimumHeight(130);
    connect(queryTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = queryTable_->currentRow();
        if (row >= 0 && row < int(queryEntries_.size()))
            setKillQueryId(queryEntries_.at(row).queryId);
    });
    qLayout->addWidget(queryTable_);

    auto *killRow = new QHBoxLayout();
    killRow->setSpacing(8);
    killQueryIdInput_ = new TextInput(qCard);
    killQueryIdInput_->setObjectName(QStringLiteral("tdengineKillQueryIdInput"));
    killQueryIdInput_->setPlaceholderText(trText(QStringLiteral("输入查询 ID（如 12345:6）")));
    killQueryPreviewBtn_ = new PushButton(trText(QStringLiteral("预览 KILL SQL")), qCard);
    killQueryPreviewBtn_->setObjectName(QStringLiteral("tdenginePreviewKillQueryBtn"));
    connect(killQueryPreviewBtn_, &PushButton::clicked, this, [this] { previewKillQuerySql(); });
    killQueryBtn_ = new PushButton(trText(QStringLiteral("终止查询")), qCard);
    connect(killQueryBtn_, &PushButton::clicked, this, [this] { onKillQuery(); });
    killRow->addWidget(new QLabel(QStringLiteral("Query ID"), qCard));
    killRow->addWidget(killQueryIdInput_, 1);
    killRow->addWidget(killQueryPreviewBtn_);
    killRow->addWidget(killQueryBtn_);
    qLayout->addLayout(killRow);
    pageLayout->addWidget(qCard);

    auto *tCard = makeCard(container);
    auto *tLayout = makeCardLayout(tCard);
    topicLoadBtn_ = addSimpleCardHeader(
        tLayout, tCard, trText(QStringLiteral("数据订阅主题 (SHOW TOPICS)")),
        QString{}, trText(QStringLiteral("刷新 TOPICS")), false,
        [this] {
            previewSqlText(trText(QStringLiteral("查询订阅主题")), buildTdengineDbaShowTopicsSql(),
                           trText(QStringLiteral("已生成 SHOW TOPICS SQL 预览")));
        },
        [this] { onLoadTopics(); });

    topicTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("主题名称")), trText(QStringLiteral("数据库")),
                    QStringLiteral("Vgroups"), trText(QStringLiteral("创建时间")), QStringLiteral("SQL")},
        QVector<int>{140, 110, 70, 150, 240}, QStringLiteral("tdengineTopicTable"), tCard);
    topicTable_->setMinimumHeight(105);
    tLayout->addWidget(topicTable_);
    pageLayout->addWidget(tCard);

    auto *sCard = makeCard(container);
    auto *sLayout = makeCardLayout(sCard);
    streamLoadBtn_ = addSimpleCardHeader(
        sLayout, sCard, trText(QStringLiteral("流计算任务 (SHOW STREAMS)")),
        QString{}, trText(QStringLiteral("刷新 STREAMS")), false,
        [this] {
            previewSqlText(trText(QStringLiteral("查询流计算任务")), buildTdengineDbaShowStreamsSql(),
                           trText(QStringLiteral("已生成 SHOW STREAMS SQL 预览")));
        },
        [this] { onLoadStreams(); });

    streamTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("流名称")), trText(QStringLiteral("源数据库")),
                    trText(QStringLiteral("目标库")), trText(QStringLiteral("目标表")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("创建时间")),
                    QStringLiteral("SQL")},
        QVector<int>{120, 100, 96, 100, 72, 145, 200}, QStringLiteral("tdengineStreamTable"), sCard);
    streamTable_->setMinimumHeight(105);
    sLayout->addWidget(streamTable_);
    pageLayout->addWidget(sCard);

    auto *dumpCard = makeCard(container);
    auto *dLayout = makeCardLayout(dumpCard, trText(QStringLiteral("taosdump 备份/恢复命令行向导（已脱敏）")));
    auto *dForm = new QFormLayout();
    dForm->setHorizontalSpacing(14);
    dForm->setVerticalSpacing(8);
    dumpDbInput_ = makeInput(dumpCard, trText(QStringLiteral("数据库名称（勾选全部数据库时可留空）")), profile_.database, QStringLiteral("tdengineDumpDbInput"));
    dumpTablesInput_ = makeInput(dumpCard, trText(QStringLiteral("可选：空格或逗号分隔表名")));
    dumpDirInput_ = makeInput(dumpCard, trText(QStringLiteral("输出目录（-o）或导入目录（-i）")), QString{}, QStringLiteral("tdengineDumpDirInput"));
    dumpConfigDirInput_ = makeInput(dumpCard, trText(QStringLiteral("可选：taos.cfg 所在目录（-c）")));
    dForm->addRow(trText(QStringLiteral("数据库")), dumpDbInput_);
    dForm->addRow(trText(QStringLiteral("指定表")), dumpTablesInput_);
    dForm->addRow(trText(QStringLiteral("数据目录")), dumpDirInput_);
    dForm->addRow(trText(QStringLiteral("配置目录")), dumpConfigDirInput_);

    auto *timeRow = new QHBoxLayout();
    timeRow->setSpacing(8);
    dumpStartInput_ = makeInput(dumpCard, trText(QStringLiteral("开始时间（-S，可选）")));
    dumpEndInput_ = makeInput(dumpCard, trText(QStringLiteral("结束时间（-E，可选）")));
    dumpThreadsSpin_ = new NumberInput(dumpCard);
    dumpThreadsSpin_->setRange(1, 64);
    dumpThreadsSpin_->setValue(4);
    timeRow->addWidget(dumpStartInput_, 1);
    timeRow->addWidget(dumpEndInput_, 1);
    timeRow->addWidget(new QLabel(trText(QStringLiteral("线程")), dumpCard));
    timeRow->addWidget(dumpThreadsSpin_);
    dForm->addRow(trText(QStringLiteral("时间范围")), timeRow);

    auto *optRow = new QHBoxLayout();
    optRow->setSpacing(14);
    dumpAllDbCheck_ = new CheckBox(trText(QStringLiteral("全部数据库 (-A)")), dumpCard);
    dumpSchemaOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅结构 (-g)")), dumpCard);
    dumpImportCheck_ = new CheckBox(trText(QStringLiteral("导入模式 (-i)")), dumpCard);
    dumpRestCheck_ = new CheckBox(trText(QStringLiteral("REST 模式 (-R)")), dumpCard);
    dumpIncludePwdCheck_ = new CheckBox(trText(QStringLiteral("包含脱敏口令占位")), dumpCard);
    dumpIncludePwdCheck_->setChecked(true);
    optRow->addWidget(dumpAllDbCheck_);
    optRow->addWidget(dumpSchemaOnlyCheck_);
    optRow->addWidget(dumpImportCheck_);
    optRow->addWidget(dumpRestCheck_);
    optRow->addWidget(dumpIncludePwdCheck_);
    optRow->addStretch(1);
    dForm->addRow(trText(QStringLiteral("选项")), optRow);
    dLayout->addLayout(dForm);

    auto *dBtnRow = new QHBoxLayout();
    auto *dSecHint = new QLabel(trText(QStringLiteral("安全提示：生成的命令始终使用 -p'<PASSWORD>' 占位符，绝不包含明文密码。")), dumpCard);
    dSecHint->setProperty("muted", true);
    dumpPreviewBtn_ = makeButton(dumpCard, trText(QStringLiteral("生成 CLI 预览")), [this] { previewTaosdumpCli(); }, false, QStringLiteral("tdenginePreviewTaosdumpBtn"));
    dumpCopyBtn_ = makeButton(dumpCard, trText(QStringLiteral("复制命令")), [this] {
        previewTaosdumpCli();
        if (auto *cb = QApplication::clipboard()) {
            const QString text = consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
            const int idx = text.lastIndexOf(QStringLiteral("taosdump "));
            if (idx >= 0) cb->setText(text.mid(idx).section(QLatin1Char('\n'), 0, 0));
        }
    });
    dBtnRow->addWidget(dSecHint, 1);
    dBtnRow->addWidget(dumpPreviewBtn_);
    dBtnRow->addWidget(dumpCopyBtn_);
    dLayout->addLayout(dBtnRow);
    pageLayout->addWidget(dumpCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TdengineToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("tdengineConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *TdengineToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("tdengineStatusLabel"));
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

void TdengineToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        QFrame *card = cards_.at(i);
        if (!card)
            continue;
        styleCardPanel(card);
        repolishWidget(card);
    }
    repolishWidget(engineBadge_);
    repolishWidget(statusBadge_);
}

void TdengineToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int TdengineToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString TdengineToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void TdengineToolsDialog::setAlterDatabaseFormValues(const QString &database,
                                                     const QString &keep,
                                                     const QString &duration,
                                                     int comp,
                                                     int buffer,
                                                     int replica,
                                                     const QString &cacheModel) {
    if (alterDbNameInput_)
        alterDbNameInput_->setText(database);
    if (alterKeepInput_)
        alterKeepInput_->setText(keep);
    if (alterDurationInput_)
        alterDurationInput_->setText(duration);
    if (alterCompSelect_) {
        const int idx = alterCompSelect_->findData(comp);
        if (idx >= 0)
            alterCompSelect_->setCurrentIndex(idx);
    }
    if (alterBufferSpin_)
        alterBufferSpin_->setValue(buffer);
    if (alterReplicaSelect_) {
        const int idx = alterReplicaSelect_->findData(replica);
        if (idx >= 0)
            alterReplicaSelect_->setCurrentIndex(idx);
    }
    if (alterCacheModelSelect_) {
        const int idx = alterCacheModelSelect_->findData(cacheModel.trimmed().toLower());
        if (idx >= 0)
            alterCacheModelSelect_->setCurrentIndex(idx);
    }
}

void TdengineToolsDialog::setKillQueryId(const QString &queryId) {
    if (killQueryIdInput_)
        killQueryIdInput_->setText(queryId);
}

void TdengineToolsDialog::setTaosdumpFormValues(const QString &database,
                                                const QString &targetDir,
                                                bool allDatabases,
                                                bool schemaOnly,
                                                bool importMode,
                                                bool useRest) {
    if (dumpDbInput_)
        dumpDbInput_->setText(database);
    if (dumpDirInput_)
        dumpDirInput_->setText(targetDir);
    if (dumpAllDbCheck_)
        dumpAllDbCheck_->setChecked(allDatabases);
    if (dumpSchemaOnlyCheck_)
        dumpSchemaOnlyCheck_->setChecked(schemaOnly);
    if (dumpImportCheck_)
        dumpImportCheck_->setChecked(importMode);
    if (dumpRestCheck_)
        dumpRestCheck_->setChecked(useRest);
}

void TdengineToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void TdengineToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void TdengineToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    repolishWidget(statusBadge_);
}

void TdengineToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, dnodeLoadBtn_, mnodeLoadBtn_, vgroupLoadBtn_, qnodeLoadBtn_,
        showStablesBtn_, insStablesBtn_, insTablesBtn_, insDatabasesBtn_,
        dbRefreshBtn_, alterApplyBtn_, flushApplyBtn_,
        queryLoadBtn_, killQueryBtn_, topicLoadBtn_, streamLoadBtn_
    };
    for (PushButton *btn : actionButtons) {
        if (btn)
            btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void TdengineToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void TdengineToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<TdengineToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<TdengineToolsDialog> self(this);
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

void TdengineToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void TdengineToolsDialog::runSqlAction(const QString &taskLabel,
                                       const QString &sql,
                                       const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<TdengineToolsDialog> self) {
        const QueryResult res = executeTdengineDbaSql(prof, sql, cancel);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, okBadge] {
            if (self.isNull())
                return;
            const QString summary = formatQueryResultSummary(res);
            self->appendConsole(summary);
            if (res.cancelled) {
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(summary);
            } else if (!res.error.isEmpty()) {
                self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                self->setStatusMessage(summary, QStringLiteral("danger"));
            } else {
                self->setHeaderBadge(okBadge, QStringLiteral("success"));
                self->setStatusMessage(summary);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void TdengineToolsDialog::runFetchSql(const QString &taskLabel,
                                      const QString &sqlComment,
                                      const QString &sql,
                                      int maxRows,
                                      std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const int boundedRows = std::max(1, std::min(maxRows, 500));
    const QueryLimits limits{boundedRows, 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<TdengineToolsDialog> self) mutable {
        const QueryResult res = executeTdengineDbaSql(prof, sql, cancel, limits);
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

void TdengineToolsDialog::previewSqlText(const QString &comment, const QString &sql, const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

void TdengineToolsDialog::previewDnodesSql() {
    previewSqlText(trText(QStringLiteral("查询数据节点")), buildTdengineDbaShowDnodesSql(), trText(QStringLiteral("已生成 SHOW DNODES SQL 预览")));
}

void TdengineToolsDialog::previewAlterDatabaseSql() {
    try {
        TdengineDbaAlterDatabaseOptions opts;
        opts.database = alterDbNameInput_->text();
        opts.keep = alterKeepInput_->text();
        opts.duration = alterDurationInput_->text();
        opts.comp = alterCompSelect_->currentData().toInt();
        opts.buffer = alterBufferSpin_->value();
        opts.replica = alterReplicaSelect_->currentData().toInt();
        opts.cacheModel = alterCacheModelSelect_->currentData().toString();
        previewSqlText(trText(QStringLiteral("修改数据库保留策略")), buildTdengineDbaAlterDatabaseSql(opts), trText(QStringLiteral("已生成 ALTER DATABASE SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TdengineToolsDialog::previewFlushDatabaseSql() {
    try {
        previewSqlText(trText(QStringLiteral("数据库刷盘")), buildTdengineDbaFlushDatabaseSql(alterDbNameInput_->text()), trText(QStringLiteral("已生成 FLUSH DATABASE SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TdengineToolsDialog::previewKillQuerySql() {
    try {
        previewSqlText(trText(QStringLiteral("终止实时查询")), buildTdengineDbaKillQuerySql(killQueryIdInput_->text()), trText(QStringLiteral("已生成 KILL QUERY SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TdengineToolsDialog::previewTaosdumpCli() {
    try {
        TdengineDbaDumpCliOptions opts;
        opts.host = profile_.host;
        opts.port = (profile_.port > 0) ? profile_.port : 6030;
        opts.user = profile_.user;
        opts.includePasswordPlaceholder = dumpIncludePwdCheck_->isChecked();
        opts.configDir = dumpConfigDirInput_->text();
        opts.targetDir = dumpDirInput_->text();
        opts.database = dumpDbInput_->text();
        opts.allDatabases = dumpAllDbCheck_->isChecked();
        opts.schemaOnly = dumpSchemaOnlyCheck_->isChecked();
        opts.importMode = dumpImportCheck_->isChecked();
        opts.useRest = dumpRestCheck_->isChecked();
        opts.restPort = (profile_.port > 0 && opts.useRest) ? profile_.port : 6041;
        opts.startTime = dumpStartInput_->text();
        opts.endTime = dumpEndInput_->text();
        opts.threads = dumpThreadsSpin_->value();
        const QString rawTables = dumpTablesInput_->text().trimmed();
        if (!rawTables.isEmpty()) {
            const QStringList parts = rawTables.split(QLatin1Char(','), Qt::SkipEmptyParts);
            for (int i = 0; i < int(parts.size()); ++i) {
                const QStringList subParts = parts.at(i).split(QLatin1Char(' '), Qt::SkipEmptyParts);
                for (int j = 0; j < int(subParts.size()); ++j)
                    opts.tables.append(subParts.at(j).trimmed());
            }
        }
        previewSqlText(trText(QStringLiteral("taosdump 命令行预览（已脱敏）")), buildTdengineDbaTaosdumpCli(opts), trText(QStringLiteral("已生成脱敏 taosdump CLI 命令")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TdengineToolsDialog::onRefreshStatus() { onLoadDnodes(); }

void TdengineToolsDialog::onLoadDnodes() {
    runFetchSql(trText(QStringLiteral("正在读取数据节点状态")), trText(QStringLiteral("查询数据节点")), buildTdengineDbaShowDnodesSql(), 200,
        [this](const QueryResult &res) { const auto rows = parseTdengineDbaDnodes(res); populateDnodeTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个数据节点")).arg(int(rows.size()))); });
}
void TdengineToolsDialog::onLoadMnodes() {
    runFetchSql(trText(QStringLiteral("正在读取管理节点状态")), trText(QStringLiteral("查询管理节点")), buildTdengineDbaShowMnodesSql(), 200,
        [this](const QueryResult &res) { const auto rows = parseTdengineDbaMnodes(res); populateMnodeTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个管理节点")).arg(int(rows.size()))); });
}
void TdengineToolsDialog::onLoadVgroups() {
    try {
        runFetchSql(trText(QStringLiteral("正在读取虚拟组分布")), trText(QStringLiteral("查询虚拟组")), buildTdengineDbaShowVgroupsSql(vgroupDbInput_->text()), 200,
            [this](const QueryResult &res) { const auto rows = parseTdengineDbaVgroups(res); populateVgroupTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个 Vgroup")).arg(int(rows.size()))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onLoadQnodes() {
    runFetchSql(trText(QStringLiteral("正在读取查询节点状态")), trText(QStringLiteral("查询计算节点")), buildTdengineDbaShowQnodesSql(), 200,
        [this](const QueryResult &res) { const auto rows = parseTdengineDbaQnodes(res); populateQnodeTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个查询节点")).arg(int(rows.size()))); });
}
void TdengineToolsDialog::onPreviewInsStablesSql() {
    try { previewSqlText(trText(QStringLiteral("超级表统计")), buildTdengineDbaInsStablesSql(stableDbInput_->text(), stableNameInput_->text(), stableLimitSpin_->value()), trText(QStringLiteral("已生成 INS_STABLES SQL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onLoadShowStables() {
    try {
        runFetchSql(trText(QStringLiteral("正在执行 SHOW STABLES")), QStringLiteral("SHOW STABLES"), buildTdengineDbaShowStablesSql(stableDbInput_->text()), 200,
            [this](const QueryResult &res) { const auto rows = parseTdengineDbaStables(res); populateStableTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个超级表")).arg(int(rows.size()))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onLoadInsStables() {
    const int limit = stableLimitSpin_->value();
    try {
        runFetchSql(trText(QStringLiteral("正在查询超级表统计")), QStringLiteral("INS_STABLES"), buildTdengineDbaInsStablesSql(stableDbInput_->text(), stableNameInput_->text(), limit), std::max(200, limit),
            [this](const QueryResult &res) { const auto rows = parseTdengineDbaStables(res); populateStableTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个超级表")).arg(int(rows.size()))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onPreviewInsTablesSql() {
    try { previewSqlText(trText(QStringLiteral("子表统计")), buildTdengineDbaInsTablesSql(subtableDbInput_->text(), subtableStableInput_->text(), subtableNameInput_->text(), subtableLimitSpin_->value()), trText(QStringLiteral("已生成 INS_TABLES SQL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onLoadInsTables() {
    const int limit = subtableLimitSpin_->value();
    try {
        runFetchSql(trText(QStringLiteral("正在查询子表分布")), QStringLiteral("INS_TABLES"), buildTdengineDbaInsTablesSql(subtableDbInput_->text(), subtableStableInput_->text(), subtableNameInput_->text(), limit), std::max(200, limit),
            [this](const QueryResult &res) { const auto rows = parseTdengineDbaTables(res); populateSubtableTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 张子表")).arg(int(rows.size()))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onPreviewInsDatabasesSql() {
    try { previewSqlText(trText(QStringLiteral("数据库汇总统计")), buildTdengineDbaInsDatabasesSql(dbStatFilterInput_->text(), dbStatLimitSpin_->value()), trText(QStringLiteral("已生成 INS_DATABASES SQL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onLoadInsDatabases() {
    const int limit = dbStatLimitSpin_->value();
    try {
        runFetchSql(trText(QStringLiteral("正在查询数据库汇总统计")), QStringLiteral("INS_DATABASES"), buildTdengineDbaInsDatabasesSql(dbStatFilterInput_->text(), limit), std::max(200, limit),
            [this](const QueryResult &res) { const auto rows = parseTdengineDbaDatabases(res); populateDbStatTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个数据库")).arg(int(rows.size()))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onLoadDatabases() {
    runFetchSql(trText(QStringLiteral("正在读取数据库列表")), QStringLiteral("SHOW DATABASES"), buildTdengineDbaShowDatabasesSql(), 200,
        [this](const QueryResult &res) { dbRetentionEntries_ = parseTdengineDbaDatabases(res); populateDbRetentionTable(dbRetentionEntries_); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个数据库")).arg(int(dbRetentionEntries_.size()))); });
}
void TdengineToolsDialog::onApplyAlterDatabase() {
    try {
        TdengineDbaAlterDatabaseOptions opts;
        opts.database = alterDbNameInput_->text();
        opts.keep = alterKeepInput_->text();
        opts.duration = alterDurationInput_->text();
        opts.comp = alterCompSelect_->currentData().toInt();
        opts.buffer = alterBufferSpin_->value();
        opts.replica = alterReplicaSelect_->currentData().toInt();
        opts.cacheModel = alterCacheModelSelect_->currentData().toString();
        runSqlAction(trText(QStringLiteral("正在执行 ALTER DATABASE")), buildTdengineDbaAlterDatabaseSql(opts), trText(QStringLiteral("完成")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onApplyFlushDatabase() {
    try { runSqlAction(trText(QStringLiteral("正在执行 FLUSH DATABASE")), buildTdengineDbaFlushDatabaseSql(alterDbNameInput_->text()), trText(QStringLiteral("完成"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onLoadQueries() {
    runFetchSql(trText(QStringLiteral("正在读取实时查询")), QStringLiteral("SHOW QUERIES"), buildTdengineDbaShowQueriesSql(), 200,
        [this](const QueryResult &res) { queryEntries_ = parseTdengineDbaQueries(res); populateQueryTable(queryEntries_); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条实时查询")).arg(int(queryEntries_.size()))); });
}
void TdengineToolsDialog::onKillQuery() {
    try { runSqlAction(trText(QStringLiteral("正在终止查询")), buildTdengineDbaKillQuerySql(killQueryIdInput_->text()), trText(QStringLiteral("完成"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void TdengineToolsDialog::onLoadTopics() {
    runFetchSql(trText(QStringLiteral("正在读取数据订阅主题")), QStringLiteral("SHOW TOPICS"), buildTdengineDbaShowTopicsSql(), 200,
        [this](const QueryResult &res) { const auto rows = parseTdengineDbaTopics(res); populateTopicTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个订阅主题")).arg(int(rows.size()))); });
}
void TdengineToolsDialog::onLoadStreams() {
    runFetchSql(trText(QStringLiteral("正在读取流计算任务")), QStringLiteral("SHOW STREAMS"), buildTdengineDbaShowStreamsSql(), 200,
        [this](const QueryResult &res) { const auto rows = parseTdengineDbaStreams(res); populateStreamTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个流计算任务")).arg(int(rows.size()))); });
}

void TdengineToolsDialog::populateDnodeTable(const QVector<TdengineDbaDnodeInfo> &rows) {
    dnodeTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kLeft, kRight, kRight, kCenter, kLeft, kLeft, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &d = rows.at(r);
        setRowValues(dnodeTable_, r, QStringList{numText(d.id), d.endpoint, numText(d.vnodes), numText(d.supportVnodes), d.status, d.createTime, d.rebootTime, d.note}, aligns);
    }
}

void TdengineToolsDialog::populateMnodeTable(const QVector<TdengineDbaMnodeInfo> &rows) {
    mnodeTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kLeft, kCenter, kCenter, kLeft, kLeft, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &m = rows.at(r);
        setRowValues(mnodeTable_, r, QStringList{numText(m.id), m.endpoint, m.role, m.status, m.createTime, m.roleTime, m.note}, aligns);
    }
}

void TdengineToolsDialog::populateVgroupTable(const QVector<TdengineDbaVgroupInfo> &rows) {
    vgroupTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kLeft, kRight, kLeft, kLeft, kLeft, kRight, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &v = rows.at(r);
        const QString v1 = v.v1Dnode > 0 ? QStringLiteral("%1 (%2)").arg(v.v1Dnode).arg(v.v1Status) : QString{};
        const QString v2 = v.v2Dnode > 0 ? QStringLiteral("%1 (%2)").arg(v.v2Dnode).arg(v.v2Status) : QString{};
        const QString v3 = v.v3Dnode > 0 ? QStringLiteral("%1 (%2)").arg(v.v3Dnode).arg(v.v3Status) : QString{};
        setRowValues(vgroupTable_, r, QStringList{numText(v.vgroupId), v.dbName, numText(v.tables), v1, v2, v3, numText(v.cacheSize), v.vgroupNote}, aligns);
    }
}

void TdengineToolsDialog::populateQnodeTable(const QVector<TdengineDbaQnodeInfo> &rows) {
    qnodeTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kLeft, kCenter, kLeft, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &q = rows.at(r);
        setRowValues(qnodeTable_, r, QStringList{numText(q.id), q.endpoint, q.status, q.createTime, q.note}, aligns);
    }
}

void TdengineToolsDialog::populateStableTable(const QVector<TdengineDbaStableInfo> &rows) {
    stableTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kLeft, kRight, kRight, kRight, kLeft, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &s = rows.at(r);
        setRowValues(stableTable_, r, QStringList{s.dbName, s.stableName, numText(s.columns), numText(s.tags), numText(s.tables), s.createTime, s.comment}, aligns);
    }
}

void TdengineToolsDialog::populateSubtableTable(const QVector<TdengineDbaSubtableInfo> &rows) {
    subtableTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kLeft, kLeft, kCenter, kRight, kRight, kLeft, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &t = rows.at(r);
        setRowValues(subtableTable_, r, QStringList{t.dbName, t.tableName, t.stableName, t.type, numText(t.vgroupId), numText(t.ttl), t.createTime, t.comment}, aligns);
    }
}

void TdengineToolsDialog::populateDbStatTable(const QVector<TdengineDbaDatabaseInfo> &rows) {
    dbStatTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kRight, kRight, kRight, kLeft, kLeft, kCenter, kCenter, kCenter, kCenter};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &d = rows.at(r);
        setRowValues(dbStatTable_, r, QStringList{d.name, numText(d.ntables), numText(d.vgroups), numText(d.replica), d.duration, d.keep, numText(d.comp), d.precision, d.status, d.walLevel}, aligns);
    }
}

void TdengineToolsDialog::populateDbRetentionTable(const QVector<TdengineDbaDatabaseInfo> &rows) {
    dbRetentionTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kRight, kRight, kRight, kLeft, kLeft, kCenter, kRight, kCenter, kCenter};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &d = rows.at(r);
        setRowValues(dbRetentionTable_, r, QStringList{d.name, numText(d.ntables), numText(d.vgroups), numText(d.replica), d.keep, d.duration, numText(d.comp), numText(d.buffer), d.cachemodel, d.status}, aligns);
    }
}

void TdengineToolsDialog::populateQueryTable(const QVector<TdengineDbaQueryInfo> &rows) {
    queryTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kLeft, kLeft, kRight, kRight, kCenter, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &q = rows.at(r);
        setRowValues(queryTable_, r, QStringList{q.queryId, q.client, q.user, numText(q.nodeId), q.timeCost, q.status, q.sql.simplified().left(200)}, aligns);
    }
}

void TdengineToolsDialog::populateTopicTable(const QVector<TdengineDbaTopicInfo> &rows) {
    topicTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kLeft, kRight, kLeft, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &t = rows.at(r);
        setRowValues(topicTable_, r, QStringList{t.topicName, t.dbName, numText(t.vgroups), t.createTime, t.sql.simplified().left(200)}, aligns);
    }
}

void TdengineToolsDialog::populateStreamTable(const QVector<TdengineDbaStreamInfo> &rows) {
    streamTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kLeft, kLeft, kLeft, kCenter, kLeft, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &s = rows.at(r);
        setRowValues(streamTable_, r, QStringList{s.streamName, s.dbName, s.targetDb, s.targetTable, s.status, s.createTime, s.sql.simplified().left(200)}, aligns);
    }
}

} // namespace quesail::ui
