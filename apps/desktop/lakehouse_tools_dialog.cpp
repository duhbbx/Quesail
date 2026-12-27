// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "lakehouse_tools_dialog.hpp"

#include "olap_deep_ops_widgets.hpp"
#include "quesail/i18n.hpp"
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

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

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

QLabel *makeMutedHint(const QString &text, QWidget *parent) {
    auto *label = new QLabel(text, parent);
    label->setProperty("muted", true);
    label->setWordWrap(true);
    return label;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}, const QString &hint = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    if (!title.isEmpty()) layout->addWidget(makeSectionTitle(title, card));
    if (!hint.isEmpty()) layout->addWidget(makeMutedHint(hint, card));
    return layout;
}

template <typename Fn>
PushButton *makeBtn(QWidget *parent, const QString &text, const char *objName, Fn &&fn,
                    bool primary = false, QVector<PushButton *> *trackBusy = nullptr) {
    auto *btn = new PushButton(text, parent);
    btn->setObjectName(QLatin1String(objName));
    if (primary) btn->setProperty("primary", true);
    QObject::connect(btn, &PushButton::clicked, parent, std::forward<Fn>(fn));
    if (trackBusy) trackBusy->append(btn);
    return btn;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size()))
                                        ? aligns.at(c)
                                        : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("default") : profile.database.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("-") : profile.user.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4  ·  %5").arg(name, host).arg(profile.port).arg(db, user);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled) return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(redactLakehouseDbaSecrets(res.error));
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows).arg(int(res.rows.size())).arg(res.elapsedMs);
}

QStringList splitCommaList(const QString &raw) {
    QStringList out;
    const QStringList parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString trimmed = parts.at(i).trimmed();
        if (!trimmed.isEmpty()) out.append(trimmed);
    }
    return out;
}

void polishWidgetStyle(QWidget *widget) {
    if (!widget) return;
    if (auto *st = widget->style()) {
        st->unpolish(widget);
        st->polish(widget);
    }
}

template <typename Fn>
void runGuarded(Fn &&fn, const std::function<void(const QString &)> &onError) {
    try {
        fn();
    } catch (const std::exception &e) {
        onError(QString::fromUtf8(e.what()));
    }
}

} // namespace

LakehouseToolsDialog::LakehouseToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("lakehouseToolsDialog"));
    setWindowTitle(trText(QStringLiteral("数据湖 DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

LakehouseToolsDialog::~LakehouseToolsDialog() {
    if (activeCancel_) activeCancel_->store(true);
}

void LakehouseToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("lakehouseSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("Catalog 与外部表")),
        trText(QStringLiteral("Delta / Iceberg 快照与优化")),
        trText(QStringLiteral("分区修复与统计")),
        trText(QStringLiteral("会话与作业诊断"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("lakehousePages"));
    auto wrapTab = [&](QWidget *mainPage, const QString &mainLabel, QWidget *extra, const QString &extraLabel) {
        auto *tabs = new QTabWidget(pages_);
        tabs->addTab(mainPage, mainLabel);
        tabs->addTab(extra, extraLabel);
        return tabs;
    };
    ddlDecompiler_ = new LakehouseDdlDecompilerWidget(profile_.driver, pages_);
    distPlanViewer_ = new DistributedPlanViewerWidget(profile_.driver, pages_);
    pages_->addWidget(wrapTab(buildCatalogPage(), trText(QStringLiteral("Catalog 浏览")), ddlDecompiler_, trText(QStringLiteral("DDL 反编译"))));
    pages_->addWidget(buildSnapshotPage());
    pages_->addWidget(buildRepairPage());
    pages_->addWidget(wrapTab(buildDiagnosticsPage(), trText(QStringLiteral("会话与锁")), distPlanViewer_, trText(QStringLiteral("分布式执行计划"))));
    topLayout->addWidget(pages_, 1);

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

QFrame *LakehouseToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *LakehouseToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *LakehouseToolsDialog::makeStyledTable(const QStringList &headers,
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
        if (widths.at(i) > 0) table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *LakehouseToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("数据湖 DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(lakehouseDbaEngineLabel(profile_.driver), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("lakehouseEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("lakehouseStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = makeBtn(card, trText(QStringLiteral("刷新状态")), "lakehouseRefreshStatusBtn",
                                [this] { onRefreshStatus(); }, false, &runButtons_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *LakehouseToolsDialog::buildCatalogPage() {
    auto *page = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 6, 0);
    pageLayout->setSpacing(12);

    auto *browseCard = makeCard(page);
    auto *browseLayout = makeCardLayout(
        browseCard, trText(QStringLiteral("Catalog 与库表浏览")),
        trText(QStringLiteral("按引擎方言生成 SHOW CATALOGS / SHOW SCHEMAS / SHOW TABLES 查询")));
    auto *browseForm = new QFormLayout();
    browseForm->setSpacing(8);
    catalogInput_ = new TextInput(browseCard);
    catalogInput_->setObjectName(QStringLiteral("lakehouseCatalogInput"));
    catalogInput_->setPlaceholderText(trText(QStringLiteral("可选，如 main（Impala 不支持）")));
    browseForm->addRow(trText(QStringLiteral("Catalog")), catalogInput_);
    schemaInput_ = new TextInput(browseCard);
    schemaInput_->setObjectName(QStringLiteral("lakehouseSchemaInput"));
    schemaInput_->setPlaceholderText(trText(QStringLiteral("如 default 或 analytics")));
    if (!profile_.database.trimmed().isEmpty()) schemaInput_->setText(profile_.database.trimmed());
    browseForm->addRow(trText(QStringLiteral("Schema / 数据库")), schemaInput_);
    browseLayout->addLayout(browseForm);

    auto *browseBtns = new QHBoxLayout();
    browseBtns->setSpacing(8);
    browseBtns->addWidget(makeBtn(browseCard, trText(QStringLiteral("预览 Catalog SQL")), "lakehousePreviewCatalogsBtn", [this] { onPreviewShowCatalogs(); }));
    browseBtns->addWidget(makeBtn(browseCard, trText(QStringLiteral("查询 Catalog")), "lakehouseRunCatalogsBtn", [this] { onRunShowCatalogs(); }, false, &runButtons_));
    browseBtns->addWidget(makeBtn(browseCard, trText(QStringLiteral("预览 Schema SQL")), "lakehousePreviewSchemasBtn", [this] { onPreviewShowSchemas(); }));
    browseBtns->addWidget(makeBtn(browseCard, trText(QStringLiteral("查询 Schema")), "lakehouseRunSchemasBtn", [this] { onRunShowSchemas(); }, false, &runButtons_));
    browseBtns->addWidget(makeBtn(browseCard, trText(QStringLiteral("预览表列表 SQL")), "lakehousePreviewTablesBtn", [this] { onPreviewShowTables(); }));
    browseBtns->addWidget(makeBtn(browseCard, trText(QStringLiteral("查询表列表")), "lakehouseRunTablesBtn", [this] { onRunShowTables(); }, true, &runButtons_));
    browseBtns->addStretch(1);
    browseLayout->addLayout(browseBtns);

    catalogTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("类型")), trText(QStringLiteral("命名空间")), trText(QStringLiteral("名称")),
                    trText(QStringLiteral("临时")), trText(QStringLiteral("附加信息"))},
        QVector<int>{90, 150, 220, 70, 0}, QStringLiteral("lakehouseCatalogTable"), browseCard);
    catalogTable_->setMinimumHeight(140);
    browseLayout->addWidget(catalogTable_);
    pageLayout->addWidget(browseCard);

    auto *metaCard = makeCard(page);
    auto *metaLayout = makeCardLayout(
        metaCard, trText(QStringLiteral("外部表结构与分区检查")),
        trText(QStringLiteral("查看 DESCRIBE EXTENDED 元数据（位置、SerDe、表属性）与分区清单")));
    auto *metaRow = new QHBoxLayout();
    metaRow->setSpacing(8);
    metaRow->addWidget(new QLabel(trText(QStringLiteral("目标表")), metaCard));
    metaTableInput_ = new TextInput(metaCard);
    metaTableInput_->setObjectName(QStringLiteral("lakehouseMetaTableInput"));
    metaTableInput_->setPlaceholderText(trText(QStringLiteral("catalog.schema.table 或 db.table")));
    metaRow->addWidget(metaTableInput_, 1);
    metaRow->addWidget(makeBtn(metaCard, trText(QStringLiteral("预览 DESCRIBE")), "lakehousePreviewDescribeBtn", [this] { onPreviewDescribeExtended(); }));
    metaRow->addWidget(makeBtn(metaCard, trText(QStringLiteral("查看元数据")), "lakehouseRunDescribeBtn", [this] { onRunDescribeExtended(); }, true, &runButtons_));
    metaRow->addWidget(makeBtn(metaCard, trText(QStringLiteral("预览分区 SQL")), "lakehousePreviewPartitionsBtn", [this] { onPreviewShowPartitions(); }));
    metaRow->addWidget(makeBtn(metaCard, trText(QStringLiteral("查看分区")), "lakehouseRunPartitionsBtn", [this] { onRunShowPartitions(); }, false, &runButtons_));
    metaLayout->addLayout(metaRow);

    describeTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("列 / 属性")), trText(QStringLiteral("类型 / 值")), trText(QStringLiteral("注释"))},
        QVector<int>{210, 290, 0}, QStringLiteral("lakehouseDescribeTable"), metaCard);
    describeTable_->setMinimumHeight(140);
    metaLayout->addWidget(describeTable_);

    partitionsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("分区")), trText(QStringLiteral("附加详情"))},
        QVector<int>{380, 0}, QStringLiteral("lakehousePartitionsTable"), metaCard);
    partitionsTable_->setMinimumHeight(120);
    metaLayout->addWidget(partitionsTable_);

    pageLayout->addWidget(metaCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *LakehouseToolsDialog::buildSnapshotPage() {
    auto *page = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 6, 0);
    pageLayout->setSpacing(12);

    auto *deltaCard = makeCard(page);
    auto *deltaLayout = makeCardLayout(
        deltaCard, trText(QStringLiteral("Delta Lake 历史与文件优化")),
        trText(QStringLiteral("支持 Databricks SQL / Spark SQL / Kyuubi 执行 DESCRIBE HISTORY、OPTIMIZE ZORDER 与 VACUUM")));
    auto *deltaForm = new QFormLayout();
    deltaForm->setSpacing(8);
    deltaTableInput_ = new TextInput(deltaCard);
    deltaTableInput_->setObjectName(QStringLiteral("lakehouseDeltaTableInput"));
    deltaTableInput_->setPlaceholderText(trText(QStringLiteral("catalog.schema.table 或 db.table")));
    deltaForm->addRow(trText(QStringLiteral("Delta 表名")), deltaTableInput_);

    auto *deltaOptRow = new QHBoxLayout();
    deltaOptRow->setSpacing(12);
    deltaLimitSpin_ = new NumberInput(deltaCard);
    deltaLimitSpin_->setRange(1, 500);
    deltaLimitSpin_->setValue(50);
    deltaOptRow->addWidget(new QLabel(trText(QStringLiteral("历史行数")), deltaCard));
    deltaOptRow->addWidget(deltaLimitSpin_);
    vacuumHoursSpin_ = new NumberInput(deltaCard);
    vacuumHoursSpin_->setRange(0, 87600);
    vacuumHoursSpin_->setValue(168);
    deltaOptRow->addWidget(new QLabel(trText(QStringLiteral("VACUUM 保留小时")), deltaCard));
    deltaOptRow->addWidget(vacuumHoursSpin_);
    deltaOptRow->addStretch(1);
    deltaForm->addRow(trText(QStringLiteral("参数设置")), deltaOptRow);

    zorderColsInput_ = new TextInput(deltaCard);
    zorderColsInput_->setObjectName(QStringLiteral("lakehouseZorderColsInput"));
    zorderColsInput_->setPlaceholderText(trText(QStringLiteral("可选，逗号分隔，如 event_date, user_id")));
    deltaForm->addRow(trText(QStringLiteral("ZORDER 列")), zorderColsInput_);
    deltaLayout->addLayout(deltaForm);

    auto *deltaBtns = new QHBoxLayout();
    deltaBtns->setSpacing(8);
    deltaBtns->addWidget(makeBtn(deltaCard, trText(QStringLiteral("预览历史 SQL")), "lakehousePreviewDeltaHistoryBtn", [this] { onPreviewDeltaHistory(); }));
    deltaBtns->addWidget(makeBtn(deltaCard, trText(QStringLiteral("查询历史")), "lakehouseRunDeltaHistoryBtn", [this] { onRunDeltaHistory(); }, false, &runButtons_));
    deltaBtns->addWidget(makeBtn(deltaCard, trText(QStringLiteral("预览 OPTIMIZE")), "lakehousePreviewOptimizeBtn", [this] { onPreviewOptimize(); }));
    deltaBtns->addWidget(makeBtn(deltaCard, trText(QStringLiteral("执行 OPTIMIZE")), "lakehouseRunOptimizeBtn", [this] { onRunOptimize(); }, true, &runButtons_));
    deltaBtns->addWidget(makeBtn(deltaCard, trText(QStringLiteral("预览 VACUUM")), "lakehousePreviewVacuumBtn", [this] { onPreviewVacuum(); }));
    deltaBtns->addWidget(makeBtn(deltaCard, trText(QStringLiteral("执行 VACUUM")), "lakehouseRunVacuumBtn", [this] { onRunVacuum(); }, false, &runButtons_));
    deltaBtns->addStretch(1);
    deltaLayout->addLayout(deltaBtns);

    deltaHistoryTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("版本")), trText(QStringLiteral("时间")), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("操作")), trText(QStringLiteral("读版本")), trText(QStringLiteral("隔离级别")),
                    trText(QStringLiteral("盲追加")), trText(QStringLiteral("参数"))},
        QVector<int>{60, 150, 110, 110, 70, 110, 70, 0}, QStringLiteral("lakehouseDeltaHistoryTable"), deltaCard);
    deltaHistoryTable_->setMinimumHeight(140);
    deltaLayout->addWidget(deltaHistoryTable_);
    pageLayout->addWidget(deltaCard);

    auto *iceCard = makeCard(page);
    auto *iceLayout = makeCardLayout(
        iceCard, trText(QStringLiteral("Iceberg 快照查询与过期清理")),
        trText(QStringLiteral("查询 <table>.snapshots 并生成 system.expire_snapshots（Hive 4 使用 ALTER TABLE EXECUTE）")));
    auto *iceForm = new QFormLayout();
    iceForm->setSpacing(8);
    icebergTableInput_ = new TextInput(iceCard);
    icebergTableInput_->setObjectName(QStringLiteral("lakehouseIcebergTableInput"));
    icebergTableInput_->setPlaceholderText(trText(QStringLiteral("catalog.schema.table 或 db.table")));
    iceForm->addRow(trText(QStringLiteral("Iceberg 表名")), icebergTableInput_);

    auto *iceParamRow = new QHBoxLayout();
    iceParamRow->setSpacing(10);
    icebergOlderThanInput_ = new TextInput(iceCard);
    icebergOlderThanInput_->setObjectName(QStringLiteral("lakehouseIcebergOlderThanInput"));
    icebergOlderThanInput_->setPlaceholderText(QStringLiteral("2026-01-01 00:00:00"));
    icebergOlderThanInput_->setText(QStringLiteral("2026-01-01 00:00:00"));
    iceParamRow->addWidget(icebergOlderThanInput_, 1);
    iceParamRow->addWidget(new QLabel(trText(QStringLiteral("保留快照数")), iceCard));
    icebergRetainLastSpin_ = new NumberInput(iceCard);
    icebergRetainLastSpin_->setRange(1, 10000);
    icebergRetainLastSpin_->setValue(5);
    iceParamRow->addWidget(icebergRetainLastSpin_);
    iceParamRow->addWidget(new QLabel(trText(QStringLiteral("查询行数")), iceCard));
    icebergLimitSpin_ = new NumberInput(iceCard);
    icebergLimitSpin_->setRange(1, 500);
    icebergLimitSpin_->setValue(50);
    iceParamRow->addWidget(icebergLimitSpin_);
    iceForm->addRow(trText(QStringLiteral("清理截止时间")), iceParamRow);
    iceLayout->addLayout(iceForm);

    auto *iceBtns = new QHBoxLayout();
    iceBtns->setSpacing(8);
    iceBtns->addWidget(makeBtn(iceCard, trText(QStringLiteral("预览快照 SQL")), "lakehousePreviewIcebergSnapshotsBtn", [this] { onPreviewIcebergSnapshots(); }));
    iceBtns->addWidget(makeBtn(iceCard, trText(QStringLiteral("查询快照")), "lakehouseRunIcebergSnapshotsBtn", [this] { onRunIcebergSnapshots(); }, false, &runButtons_));
    iceBtns->addWidget(makeBtn(iceCard, trText(QStringLiteral("预览 expire_snapshots")), "lakehousePreviewIcebergExpireBtn", [this] { onPreviewIcebergExpire(); }));
    iceBtns->addWidget(makeBtn(iceCard, trText(QStringLiteral("执行清理")), "lakehouseRunIcebergExpireBtn", [this] { onRunIcebergExpire(); }, false, &runButtons_));
    iceBtns->addStretch(1);
    iceLayout->addLayout(iceBtns);

    icebergSnapshotsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("提交时间")), trText(QStringLiteral("快照 ID")), trText(QStringLiteral("父快照 ID")),
                    trText(QStringLiteral("操作")), trText(QStringLiteral("Manifest 列表")), trText(QStringLiteral("摘要"))},
        QVector<int>{150, 150, 150, 90, 210, 0}, QStringLiteral("lakehouseIcebergSnapshotsTable"), iceCard);
    icebergSnapshotsTable_->setMinimumHeight(140);
    iceLayout->addWidget(icebergSnapshotsTable_);
    pageLayout->addWidget(iceCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *LakehouseToolsDialog::buildRepairPage() {
    auto *page = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 6, 0);
    pageLayout->setSpacing(12);

    auto *repairCard = makeCard(page);
    auto *repairLayout = makeCardLayout(
        repairCard, trText(QStringLiteral("分区修复与统计信息收集")),
        trText(QStringLiteral("按引擎生成 MSCK REPAIR TABLE / ALTER TABLE RECOVER PARTITIONS 与 ANALYZE TABLE / COMPUTE STATS")));
    auto *repairForm = new QFormLayout();
    repairForm->setSpacing(8);
    repairTableInput_ = new TextInput(repairCard);
    repairTableInput_->setObjectName(QStringLiteral("lakehouseRepairTableInput"));
    repairTableInput_->setPlaceholderText(trText(QStringLiteral("catalog.schema.table 或 db.table")));
    repairForm->addRow(trText(QStringLiteral("目标表名")), repairTableInput_);

    auto *optsRow = new QHBoxLayout();
    optsRow->setSpacing(16);
    repairSyncCheck_ = new CheckBox(trText(QStringLiteral("同步删除失效分区（SYNC PARTITIONS / SYNC METADATA）")), repairCard);
    analyzeAllColsCheck_ = new CheckBox(trText(QStringLiteral("统计全列（FOR ALL COLUMNS）")), repairCard);
    analyzeAllColsCheck_->setChecked(true);
    optsRow->addWidget(repairSyncCheck_);
    optsRow->addWidget(analyzeAllColsCheck_);
    optsRow->addStretch(1);
    repairForm->addRow(trText(QStringLiteral("选项")), optsRow);
    repairLayout->addLayout(repairForm);

    auto *repairBtns = new QHBoxLayout();
    repairBtns->setSpacing(8);
    repairBtns->addWidget(makeBtn(repairCard, trText(QStringLiteral("预览分区修复 SQL")), "lakehousePreviewMsckBtn", [this] { onPreviewMsckRepair(); }));
    repairBtns->addWidget(makeBtn(repairCard, trText(QStringLiteral("执行分区修复")), "lakehouseRunMsckBtn", [this] { onRunMsckRepair(); }, true, &runButtons_));
    repairBtns->addWidget(makeBtn(repairCard, trText(QStringLiteral("预览统计 SQL")), "lakehousePreviewAnalyzeBtn", [this] { onPreviewAnalyzeTable(); }));
    repairBtns->addWidget(makeBtn(repairCard, trText(QStringLiteral("收集统计信息")), "lakehouseRunAnalyzeBtn", [this] { onRunAnalyzeTable(); }, false, &runButtons_));
    repairBtns->addStretch(1);
    repairLayout->addLayout(repairBtns);
    pageLayout->addWidget(repairCard);

    auto *impalaCard = makeCard(page);
    auto *impalaLayout = makeCardLayout(
        impalaCard, trText(QStringLiteral("Impala 元数据缓存刷新")),
        trText(QStringLiteral("生成 INVALIDATE METADATA [<table>] 与 REFRESH <table>，用于在 Hive/Spark 写入后同步 Impala Catalogd")));
    auto *impalaRow = new QHBoxLayout();
    impalaRow->setSpacing(8);
    impalaRow->addWidget(new QLabel(trText(QStringLiteral("目标表（可选）")), impalaCard));
    impalaMetaTableInput_ = new TextInput(impalaCard);
    impalaMetaTableInput_->setObjectName(QStringLiteral("lakehouseImpalaMetaTableInput"));
    impalaMetaTableInput_->setPlaceholderText(trText(QStringLiteral("留空表示全量 INVALIDATE METADATA")));
    impalaRow->addWidget(impalaMetaTableInput_, 1);
    impalaRow->addWidget(makeBtn(impalaCard, trText(QStringLiteral("预览 INVALIDATE")), "lakehousePreviewInvalidateBtn", [this] { onPreviewImpalaInvalidate(); }));
    impalaRow->addWidget(makeBtn(impalaCard, trText(QStringLiteral("执行 INVALIDATE")), "lakehouseRunInvalidateBtn", [this] { onRunImpalaInvalidate(); }, false, &runButtons_));
    impalaRow->addWidget(makeBtn(impalaCard, trText(QStringLiteral("预览 REFRESH")), "lakehousePreviewRefreshBtn", [this] { onPreviewImpalaRefresh(); }));
    impalaRow->addWidget(makeBtn(impalaCard, trText(QStringLiteral("执行 REFRESH")), "lakehouseRunRefreshBtn", [this] { onRunImpalaRefresh(); }, false, &runButtons_));
    impalaLayout->addLayout(impalaRow);
    pageLayout->addWidget(impalaCard);

    auto *resCard = makeCard(page);
    auto *resLayout = makeCardLayout(resCard, trText(QStringLiteral("执行返回明细")));
    repairResultTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("结果")), trText(QStringLiteral("详情"))},
        QVector<int>{240, 0}, QStringLiteral("lakehouseRepairResultTable"), resCard);
    repairResultTable_->setMinimumHeight(180);
    resLayout->addWidget(repairResultTable_);
    pageLayout->addWidget(resCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *LakehouseToolsDialog::buildDiagnosticsPage() {
    auto *page = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 6, 0);
    pageLayout->setSpacing(12);

    auto *confCard = makeCard(page);
    auto *confLayout = makeCardLayout(
        confCard, trText(QStringLiteral("会话配置诊断（SET -v）")),
        trText(QStringLiteral("自动脱敏 password / token / secret / access_key 等敏感配置值")));
    auto *confRow = new QHBoxLayout();
    confRow->setSpacing(8);
    confRow->addWidget(new QLabel(trText(QStringLiteral("配置项")), confCard));
    confFilterInput_ = new TextInput(confCard);
    confFilterInput_->setObjectName(QStringLiteral("lakehouseConfFilterInput"));
    confFilterInput_->setPlaceholderText(trText(QStringLiteral("留空查看全部 SET -v，或输入如 spark.sql.shuffle.partitions")));
    confRow->addWidget(confFilterInput_, 1);
    confRow->addWidget(makeBtn(confCard, trText(QStringLiteral("预览 SET SQL")), "lakehousePreviewConfBtn", [this] { onPreviewShowConf(); }));
    confRow->addWidget(makeBtn(confCard, trText(QStringLiteral("读取配置")), "lakehouseRunConfBtn", [this] { onRunShowConf(); }, true, &runButtons_));
    confLayout->addLayout(confRow);

    confTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("键")), trText(QStringLiteral("值")), trText(QStringLiteral("说明"))},
        QVector<int>{280, 220, 0}, QStringLiteral("lakehouseConfTable"), confCard);
    confTable_->setMinimumHeight(140);
    confLayout->addWidget(confTable_);
    pageLayout->addWidget(confCard);

    auto *lockCard = makeCard(page);
    auto *lockLayout = makeCardLayout(
        lockCard, trText(QStringLiteral("压缩任务与表锁状态")),
        trText(QStringLiteral("查看 Hive / Spark / Kyuubi 的 SHOW COMPACTIONS 与 SHOW LOCKS")));
    auto *compRow = new QHBoxLayout();
    compRow->setSpacing(8);
    compRow->addWidget(new QLabel(trText(QStringLiteral("压缩库名")), lockCard));
    compactionDbInput_ = new TextInput(lockCard);
    compactionDbInput_->setObjectName(QStringLiteral("lakehouseCompactionDbInput"));
    compactionDbInput_->setPlaceholderText(trText(QStringLiteral("可选，留空查看全部数据库")));
    compRow->addWidget(compactionDbInput_, 1);
    compRow->addWidget(makeBtn(lockCard, trText(QStringLiteral("预览压缩 SQL")), "lakehousePreviewCompactionsBtn", [this] { onPreviewShowCompactions(); }));
    compRow->addWidget(makeBtn(lockCard, trText(QStringLiteral("查询压缩")), "lakehouseRunCompactionsBtn", [this] { onRunShowCompactions(); }, false, &runButtons_));
    lockLayout->addLayout(compRow);

    compactionsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("ID")), trText(QStringLiteral("库名")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("分区")), trText(QStringLiteral("类型")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("Worker")), trText(QStringLiteral("开始时间")), trText(QStringLiteral("耗时"))},
        QVector<int>{60, 100, 120, 120, 80, 90, 90, 130, 0}, QStringLiteral("lakehouseCompactionsTable"), lockCard);
    compactionsTable_->setMinimumHeight(110);
    lockLayout->addWidget(compactionsTable_);

    auto *lkRow = new QHBoxLayout();
    lkRow->setSpacing(8);
    lkRow->addWidget(new QLabel(trText(QStringLiteral("锁表名")), lockCard));
    lockTableInput_ = new TextInput(lockCard);
    lockTableInput_->setObjectName(QStringLiteral("lakehouseLockTableInput"));
    lockTableInput_->setPlaceholderText(trText(QStringLiteral("可选，留空查看全部锁")));
    lkRow->addWidget(lockTableInput_, 1);
    lockExtendedCheck_ = new CheckBox(QStringLiteral("EXTENDED"), lockCard);
    lkRow->addWidget(lockExtendedCheck_);
    lkRow->addWidget(makeBtn(lockCard, trText(QStringLiteral("预览锁 SQL")), "lakehousePreviewLocksBtn", [this] { onPreviewShowLocks(); }));
    lkRow->addWidget(makeBtn(lockCard, trText(QStringLiteral("查询表锁")), "lakehouseRunLocksBtn", [this] { onRunShowLocks(); }, false, &runButtons_));
    lockLayout->addLayout(lkRow);

    locksTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("锁 ID")), trText(QStringLiteral("库名")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("分区")), trText(QStringLiteral("状态")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("事务 ID")), trText(QStringLiteral("用户")), trText(QStringLiteral("主机"))},
        QVector<int>{70, 95, 115, 110, 85, 90, 85, 85, 0}, QStringLiteral("lakehouseLocksTable"), lockCard);
    locksTable_->setMinimumHeight(110);
    lockLayout->addWidget(locksTable_);
    pageLayout->addWidget(lockCard);

    auto *cancelCard = makeCard(page);
    auto *cancelLayout = makeCardLayout(
        cancelCard, trText(QStringLiteral("查询取消预览")),
        trText(QStringLiteral("生成对应引擎的 KILL QUERY 或 REST API 取消命令（绝不包含明文密码）")));
    auto *cancelRow = new QHBoxLayout();
    cancelRow->setSpacing(8);
    cancelRow->addWidget(new QLabel(trText(QStringLiteral("查询 / 作业 ID")), cancelCard));
    cancelQueryIdInput_ = new TextInput(cancelCard);
    cancelQueryIdInput_->setObjectName(QStringLiteral("lakehouseCancelQueryIdInput"));
    cancelQueryIdInput_->setPlaceholderText(trText(QStringLiteral("输入 Query ID / Statement ID / Job ID")));
    cancelRow->addWidget(cancelQueryIdInput_, 1);
    cancelRow->addWidget(makeBtn(cancelCard, trText(QStringLiteral("生成取消预览")), "lakehousePreviewCancelBtn", [this] { onPreviewCancelQuery(); }));
    cancelLayout->addLayout(cancelRow);
    pageLayout->addWidget(cancelCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *LakehouseToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(8);
    header->addWidget(makeSectionTitle(trText(QStringLiteral("执行日志与 SQL 预览")), card, 0));
    header->addStretch(1);
    header->addWidget(makeBtn(card, trText(QStringLiteral("复制")), "lakehouseCopyConsoleBtn", [this] {
        if (consoleOutput_) {
            if (auto *cb = QApplication::clipboard()) cb->setText(consoleOutput_->toPlainText());
            setStatusMessage(trText(QStringLiteral("已复制日志内容")));
        }
    }));
    header->addWidget(makeBtn(card, trText(QStringLiteral("清空")), "lakehouseClearConsoleBtn", [this] {
        if (consoleOutput_) consoleOutput_->clear();
        setStatusMessage(trText(QStringLiteral("已清空日志")));
    }));
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("lakehouseConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    consoleOutput_->setProperty("i18nSkip", true);
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *LakehouseToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 2, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("lakehouseFooterStatus"));
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = makeBtn(bar, trText(QStringLiteral("取消任务")), "lakehouseCancelTaskBtn",
                         [this] { cancelActiveTask(); });
    cancelBtn_->setEnabled(false);
    layout->addWidget(cancelBtn_);

    closeBtn_ = makeBtn(bar, trText(QStringLiteral("关闭")), "lakehouseCloseBtn", [this] { close(); });
    layout->addWidget(closeBtn_);
    return bar;
}

void LakehouseToolsDialog::refreshThemeStyles() {
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (cards_.at(i)) styleCardPanel(cards_.at(i));
    }
    polishWidgetStyle(engineBadge_);
    polishWidgetStyle(statusBadge_);
}

void LakehouseToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_) return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int LakehouseToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString LakehouseToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void LakehouseToolsDialog::setCatalogFilterValues(const QString &catalog, const QString &schema, const QString &tablePath) {
    if (catalogInput_) catalogInput_->setText(catalog);
    if (schemaInput_) schemaInput_->setText(schema);
    if (metaTableInput_) metaTableInput_->setText(tablePath);
}

void LakehouseToolsDialog::setSnapshotFormValues(const QString &tablePath, const QString &zorderCols,
                                                 int retainHours, const QString &olderThan, int retainLast) {
    if (deltaTableInput_) deltaTableInput_->setText(tablePath);
    if (icebergTableInput_) icebergTableInput_->setText(tablePath);
    if (zorderColsInput_) zorderColsInput_->setText(zorderCols);
    if (vacuumHoursSpin_) vacuumHoursSpin_->setValue(retainHours);
    if (icebergOlderThanInput_ && !olderThan.isEmpty()) icebergOlderThanInput_->setText(olderThan);
    if (icebergRetainLastSpin_) icebergRetainLastSpin_->setValue(retainLast);
}

void LakehouseToolsDialog::setRepairFormValues(const QString &tablePath, bool syncPartitions, bool allColumns) {
    if (repairTableInput_) repairTableInput_->setText(tablePath);
    if (impalaMetaTableInput_) impalaMetaTableInput_->setText(tablePath);
    if (repairSyncCheck_) repairSyncCheck_->setChecked(syncPartitions);
    if (analyzeAllColsCheck_) analyzeAllColsCheck_->setChecked(allColumns);
}

void LakehouseToolsDialog::setDiagnosticsFormValues(const QString &confFilter, const QString &dbOrTable, const QString &queryId) {
    if (confFilterInput_) confFilterInput_->setText(confFilter);
    if (compactionDbInput_) compactionDbInput_->setText(dbOrTable);
    if (lockTableInput_) lockTableInput_->setText(dbOrTable);
    if (cancelQueryIdInput_) cancelQueryIdInput_->setText(queryId);
}

void LakehouseToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_) return;
    if (!consoleOutput_->toPlainText().isEmpty()) consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(redactLakehouseDbaSecrets(text));
}

void LakehouseToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void LakehouseToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_) return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    polishWidgetStyle(statusBadge_);
}

void LakehouseToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    for (int i = 0; i < int(runButtons_.size()); ++i) {
        if (runButtons_.at(i)) runButtons_.at(i)->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty()) setStatusMessage(message);
    }
}

void LakehouseToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void LakehouseToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<LakehouseToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<LakehouseToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = redactLakehouseDbaSecrets(QString::fromUtf8(e.what()));
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (!self.isNull()) self->finishWorkerWithError(err);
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

void LakehouseToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void LakehouseToolsDialog::previewSqlText(const QString &comment, const QString &sql, const QString &statusMsg) {
    appendConsole(comment.isEmpty() ? sql : QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

void LakehouseToolsDialog::runSqlAction(const QString &taskLabel, const QString &sql,
                                        const QString &okBadge, bool populateGenericTable) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge, populateGenericTable](
                               const Cancellation &cancel, QPointer<LakehouseToolsDialog> self) {
        const QueryResult res = executeLakehouseDbaSql(prof, sql, cancel);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, okBadge, populateGenericTable] {
            if (self.isNull()) return;
            const QString summary = formatQueryResultSummary(res);
            self->appendConsole(summary);
            if (populateGenericTable && res.error.isEmpty() && !res.cancelled)
                self->populateGenericResultTable(self->repairResultTable_, res);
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

void LakehouseToolsDialog::runFetchSql(const QString &taskLabel, const QString &sqlComment,
                                       const QString &sql, int maxRows,
                                       std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<LakehouseToolsDialog> self) mutable {
        const QueryResult res = executeLakehouseDbaSql(prof, sql, cancel, limits);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (self.isNull()) return;
            if (res.cancelled) {
                const QString msg = trText(QStringLiteral("操作已取消"));
                self->appendConsole(msg);
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(msg);
            } else if (!res.error.isEmpty()) {
                self->finishWorkerWithError(redactLakehouseDbaSecrets(res.error));
                return;
            } else if (onSuccess) {
                onSuccess(res);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

// ---------------------------------------------------------------------------
// Slot Handlers
// ---------------------------------------------------------------------------

void LakehouseToolsDialog::onRefreshStatus() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在检测数据湖连接状态")), QStringLiteral("Status Check"),
                    buildLakehouseDbaShowSchemasSql(profile_.driver), 50,
                    [this](const QueryResult &res) {
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("连接正常，可见 %1 个 Schema/库")).arg(int(res.rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LakehouseToolsDialog::onPreviewShowCatalogs() {
    runGuarded([this] { previewSqlText(QStringLiteral("SHOW CATALOGS"), buildLakehouseDbaShowCatalogsSql(profile_.driver), trText(QStringLiteral("已生成 Catalog 查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunShowCatalogs() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取 Catalog 列表")), QStringLiteral("SHOW CATALOGS"),
                    buildLakehouseDbaShowCatalogsSql(profile_.driver), 200, [this](const QueryResult &res) {
                        const auto entries = parseLakehouseDbaCatalogList(res, QStringLiteral("CATALOG"));
                        populateCatalogTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个 Catalog")).arg(int(entries.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewShowSchemas() {
    runGuarded([this] { previewSqlText(QStringLiteral("SHOW SCHEMAS"), buildLakehouseDbaShowSchemasSql(profile_.driver, catalogInput_->text()), trText(QStringLiteral("已生成 Schema 查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunShowSchemas() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取 Schema 列表")), QStringLiteral("SHOW SCHEMAS"),
                    buildLakehouseDbaShowSchemasSql(profile_.driver, catalogInput_->text()), 200, [this](const QueryResult &res) {
                        const auto entries = parseLakehouseDbaCatalogList(res, QStringLiteral("SCHEMA"));
                        populateCatalogTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个 Schema")).arg(int(entries.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewShowTables() {
    runGuarded([this] { previewSqlText(QStringLiteral("SHOW TABLES"), buildLakehouseDbaShowTablesSql(profile_.driver, schemaInput_->text(), catalogInput_->text()), trText(QStringLiteral("已生成表列表 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunShowTables() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取表列表")), QStringLiteral("SHOW TABLES"),
                    buildLakehouseDbaShowTablesSql(profile_.driver, schemaInput_->text(), catalogInput_->text()), 200, [this](const QueryResult &res) {
                        const auto entries = parseLakehouseDbaCatalogList(res, QStringLiteral("TABLE"));
                        populateCatalogTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 张表")).arg(int(entries.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewDescribeExtended() {
    runGuarded([this] { previewSqlText(QStringLiteral("DESCRIBE EXTENDED"), buildLakehouseDbaDescribeExtendedSql(profile_.driver, metaTableInput_->text()), trText(QStringLiteral("已生成 DESCRIBE EXTENDED 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LakehouseToolsDialog::onRunDescribeExtended() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取表元数据")), QStringLiteral("DESCRIBE EXTENDED"),
                    buildLakehouseDbaDescribeExtendedSql(profile_.driver, metaTableInput_->text()), 200, [this](const QueryResult &res) {
                        const auto rows = parseLakehouseDbaDescribeExtended(res);
                        populateDescribeTable(rows);
                        setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 行元数据")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LakehouseToolsDialog::onPreviewShowPartitions() {
    runGuarded([this] { previewSqlText(QStringLiteral("SHOW PARTITIONS"), buildLakehouseDbaShowPartitionsSql(profile_.driver, metaTableInput_->text()), trText(QStringLiteral("已生成 SHOW PARTITIONS 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LakehouseToolsDialog::onRunShowPartitions() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取分区列表")), QStringLiteral("SHOW PARTITIONS"),
                    buildLakehouseDbaShowPartitionsSql(profile_.driver, metaTableInput_->text()), 200, [this](const QueryResult &res) {
                        const auto parts = parseLakehouseDbaPartitions(res);
                        populatePartitionsTable(parts);
                        setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个分区")).arg(int(parts.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LakehouseToolsDialog::onPreviewDeltaHistory() {
    runGuarded([this] { previewSqlText(QStringLiteral("Delta History"), buildLakehouseDbaDeltaHistorySql(profile_.driver, deltaTableInput_->text(), deltaLimitSpin_->value()), trText(QStringLiteral("已生成 Delta 历史 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunDeltaHistory() {
    runGuarded([this] {
        const int limit = deltaLimitSpin_->value();
        runFetchSql(trText(QStringLiteral("正在读取 Delta 历史版本")), QStringLiteral("Delta History"),
                    buildLakehouseDbaDeltaHistorySql(profile_.driver, deltaTableInput_->text(), limit), std::max(50, limit), [this](const QueryResult &res) {
                        const auto entries = parseLakehouseDbaDeltaHistory(res);
                        populateDeltaHistoryTable(entries);
                        setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条 Delta 历史记录")).arg(int(entries.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewOptimize() {
    runGuarded([this] { previewSqlText(QStringLiteral("Delta OPTIMIZE"), buildLakehouseDbaOptimizeSql(profile_.driver, deltaTableInput_->text(), splitCommaList(zorderColsInput_->text())), trText(QStringLiteral("已生成 OPTIMIZE SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunOptimize() {
    runGuarded([this] { runSqlAction(trText(QStringLiteral("正在执行 Delta OPTIMIZE")), buildLakehouseDbaOptimizeSql(profile_.driver, deltaTableInput_->text(), splitCommaList(zorderColsInput_->text())), trText(QStringLiteral("完成"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewVacuum() {
    runGuarded([this] { previewSqlText(QStringLiteral("Delta VACUUM"), buildLakehouseDbaVacuumSql(profile_.driver, deltaTableInput_->text(), vacuumHoursSpin_->value()), trText(QStringLiteral("已生成 VACUUM SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunVacuum() {
    runGuarded([this] { runSqlAction(trText(QStringLiteral("正在执行 Delta VACUUM")), buildLakehouseDbaVacuumSql(profile_.driver, deltaTableInput_->text(), vacuumHoursSpin_->value()), trText(QStringLiteral("完成"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewIcebergSnapshots() {
    runGuarded([this] { previewSqlText(QStringLiteral("Iceberg Snapshots"), buildLakehouseDbaIcebergSnapshotsSql(profile_.driver, icebergTableInput_->text(), icebergLimitSpin_->value()), trText(QStringLiteral("已生成 Iceberg 快照查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunIcebergSnapshots() {
    runGuarded([this] {
        const int limit = icebergLimitSpin_->value();
        runFetchSql(trText(QStringLiteral("正在读取 Iceberg 快照")), QStringLiteral("Iceberg Snapshots"),
                    buildLakehouseDbaIcebergSnapshotsSql(profile_.driver, icebergTableInput_->text(), limit), std::max(50, limit), [this](const QueryResult &res) {
                        const auto snaps = parseLakehouseDbaIcebergSnapshots(res);
                        populateIcebergSnapshotsTable(snaps);
                        setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条 Iceberg 快照")).arg(int(snaps.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewIcebergExpire() {
    runGuarded([this] { previewSqlText(QStringLiteral("Iceberg Expire Snapshots"), buildLakehouseDbaIcebergExpireSnapshotsSql(profile_.driver, icebergTableInput_->text(), icebergOlderThanInput_->text(), icebergRetainLastSpin_->value()), trText(QStringLiteral("已生成 expire_snapshots SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunIcebergExpire() {
    runGuarded([this] { runSqlAction(trText(QStringLiteral("正在清理过期 Iceberg 快照")), buildLakehouseDbaIcebergExpireSnapshotsSql(profile_.driver, icebergTableInput_->text(), icebergOlderThanInput_->text(), icebergRetainLastSpin_->value()), trText(QStringLiteral("完成"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewMsckRepair() {
    runGuarded([this] { previewSqlText(QStringLiteral("Partition Repair"), buildLakehouseDbaMsckRepairSql(profile_.driver, repairTableInput_->text(), repairSyncCheck_->isChecked()), trText(QStringLiteral("已生成分区修复 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LakehouseToolsDialog::onRunMsckRepair() {
    runGuarded([this] { runSqlAction(trText(QStringLiteral("正在执行分区修复")), buildLakehouseDbaMsckRepairSql(profile_.driver, repairTableInput_->text(), repairSyncCheck_->isChecked()), trText(QStringLiteral("完成")), true); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LakehouseToolsDialog::onPreviewAnalyzeTable() {
    runGuarded([this] { previewSqlText(QStringLiteral("Table Statistics"), buildLakehouseDbaAnalyzeTableSql(profile_.driver, repairTableInput_->text(), analyzeAllColsCheck_->isChecked()), trText(QStringLiteral("已生成统计信息收集 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LakehouseToolsDialog::onRunAnalyzeTable() {
    runGuarded([this] { runSqlAction(trText(QStringLiteral("正在收集表统计信息")), buildLakehouseDbaAnalyzeTableSql(profile_.driver, repairTableInput_->text(), analyzeAllColsCheck_->isChecked()), trText(QStringLiteral("完成")), true); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LakehouseToolsDialog::onPreviewImpalaInvalidate() {
    runGuarded([this] { previewSqlText(QStringLiteral("Impala INVALIDATE METADATA"), buildLakehouseDbaImpalaInvalidateMetadataSql(impalaMetaTableInput_->text()), trText(QStringLiteral("已生成 INVALIDATE METADATA 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LakehouseToolsDialog::onRunImpalaInvalidate() {
    if (lakehouseDbaEngineFamily(profile_.driver) != LakehouseDbaEngineFamily::Impala) {
        setStatusMessage(trText(QStringLiteral("INVALIDATE METADATA 仅适用于 Impala 连接")), QStringLiteral("warning"));
        return;
    }
    runGuarded([this] { runSqlAction(trText(QStringLiteral("正在执行 INVALIDATE METADATA")), buildLakehouseDbaImpalaInvalidateMetadataSql(impalaMetaTableInput_->text()), trText(QStringLiteral("完成")), true); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LakehouseToolsDialog::onPreviewImpalaRefresh() {
    runGuarded([this] { previewSqlText(QStringLiteral("Impala REFRESH"), buildLakehouseDbaImpalaRefreshTableSql(impalaMetaTableInput_->text()), trText(QStringLiteral("已生成 REFRESH 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LakehouseToolsDialog::onRunImpalaRefresh() {
    if (lakehouseDbaEngineFamily(profile_.driver) != LakehouseDbaEngineFamily::Impala) {
        setStatusMessage(trText(QStringLiteral("REFRESH 仅适用于 Impala 连接")), QStringLiteral("warning"));
        return;
    }
    runGuarded([this] { runSqlAction(trText(QStringLiteral("正在执行 REFRESH")), buildLakehouseDbaImpalaRefreshTableSql(impalaMetaTableInput_->text()), trText(QStringLiteral("完成")), true); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LakehouseToolsDialog::onPreviewShowConf() {
    runGuarded([this] { previewSqlText(QStringLiteral("Session Conf"), buildLakehouseDbaShowConfSql(profile_.driver, confFilterInput_->text()), trText(QStringLiteral("已生成会话配置查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LakehouseToolsDialog::onRunShowConf() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取会话配置")), QStringLiteral("Session Conf"),
                    buildLakehouseDbaShowConfSql(profile_.driver, confFilterInput_->text()), 500, [this](const QueryResult &res) {
                        const auto entries = parseLakehouseDbaConf(res);
                        populateConfTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 项会话配置（敏感值已脱敏）")).arg(int(entries.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LakehouseToolsDialog::onPreviewShowCompactions() {
    runGuarded([this] { previewSqlText(QStringLiteral("SHOW COMPACTIONS"), buildLakehouseDbaShowCompactionsSql(profile_.driver, compactionDbInput_->text()), trText(QStringLiteral("已生成 SHOW COMPACTIONS SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunShowCompactions() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取压缩任务列表")), QStringLiteral("SHOW COMPACTIONS"),
                    buildLakehouseDbaShowCompactionsSql(profile_.driver, compactionDbInput_->text()), 200, [this](const QueryResult &res) {
                        const auto entries = parseLakehouseDbaCompactions(res);
                        populateCompactionsTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条压缩任务")).arg(int(entries.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewShowLocks() {
    runGuarded([this] { previewSqlText(QStringLiteral("SHOW LOCKS"), buildLakehouseDbaShowLocksSql(profile_.driver, lockTableInput_->text(), lockExtendedCheck_->isChecked()), trText(QStringLiteral("已生成 SHOW LOCKS SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}
void LakehouseToolsDialog::onRunShowLocks() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取表锁信息")), QStringLiteral("SHOW LOCKS"),
                    buildLakehouseDbaShowLocksSql(profile_.driver, lockTableInput_->text(), lockExtendedCheck_->isChecked()), 200, [this](const QueryResult &res) {
                        const auto entries = parseLakehouseDbaLocks(res);
                        populateLocksTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条表锁记录")).arg(int(entries.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("warning")); });
}

void LakehouseToolsDialog::onPreviewCancelQuery() {
    runGuarded([this] {
        appendConsole(buildLakehouseDbaCancelQueryPreview(profile_.driver, cancelQueryIdInput_->text()));
        setStatusMessage(trText(QStringLiteral("已生成查询取消命令预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

// ---------------------------------------------------------------------------
// Table Populators
// ---------------------------------------------------------------------------

void LakehouseToolsDialog::populateCatalogTable(const QVector<LakehouseDbaCatalogEntry> &entries) {
    catalogTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter
    };
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowValues(catalogTable_, r, QStringList{e.kind, e.namespaceName, e.name, e.isTemporary ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), e.extra}, aligns);
    }
}

void LakehouseToolsDialog::populateDescribeTable(const QVector<LakehouseDbaTableDescribeRow> &rows) {
    describeTable_->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &row = rows.at(r);
        setRowValues(describeTable_, r, QStringList{row.colName, row.dataType, row.comment});
    }
}

void LakehouseToolsDialog::populatePartitionsTable(const QVector<LakehouseDbaPartitionEntry> &entries) {
    partitionsTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &p = entries.at(r);
        setRowValues(partitionsTable_, r, QStringList{p.partition, p.detail});
    }
}

void LakehouseToolsDialog::populateDeltaHistoryTable(const QVector<LakehouseDbaDeltaHistoryEntry> &entries) {
    deltaHistoryTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter
    };
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowValues(deltaHistoryTable_, r, QStringList{
            QString::number(e.version), e.timestamp, e.userName, e.operation,
            e.readVersion, e.isolationLevel, e.isBlindAppend, e.operationParameters
        }, aligns);
    }
}

void LakehouseToolsDialog::populateIcebergSnapshotsTable(const QVector<LakehouseDbaIcebergSnapshot> &entries) {
    icebergSnapshotsTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &s = entries.at(r);
        setRowValues(icebergSnapshotsTable_, r, QStringList{
            s.committedAt, s.snapshotId, s.parentId, s.operation, s.manifestList, s.summary
        });
    }
}

void LakehouseToolsDialog::populateGenericResultTable(QTableWidget *table, const QueryResult &result) {
    if (!table) return;
    const int colCount = std::max(1, int(result.columns.size()));
    table->setColumnCount(colCount);
    table->setHorizontalHeaderLabels(result.columns.isEmpty() ? QStringList{trText(QStringLiteral("结果"))} : result.columns);
    const int rowCount = std::min(int(result.rows.size()), 200);
    table->setRowCount(rowCount);
    for (int r = 0; r < rowCount; ++r) {
        const auto &row = result.rows.at(r);
        QStringList vals;
        vals.reserve(colCount);
        for (int c = 0; c < colCount; ++c)
            vals.append(c < int(row.size()) ? redactLakehouseDbaSecrets(row.at(c).toString()) : QString{});
        setRowValues(table, r, vals);
    }
}

void LakehouseToolsDialog::populateConfTable(const QVector<LakehouseDbaConfEntry> &entries) {
    confTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowValues(confTable_, r, QStringList{e.key, e.value, e.meaning});
    }
}

void LakehouseToolsDialog::populateCompactionsTable(const QVector<LakehouseDbaCompactionEntry> &entries) {
    compactionsTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowValues(compactionsTable_, r, QStringList{
            e.compactionId, e.dbname, e.tabname, e.partname, e.type, e.state,
            e.workerId, e.startTime, e.duration
        });
    }
}

void LakehouseToolsDialog::populateLocksTable(const QVector<LakehouseDbaLockEntry> &entries) {
    locksTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowValues(locksTable_, r, QStringList{
            e.lockId, e.database, e.table, e.partition, e.lockState,
            e.lockType, e.transactionId, e.user, e.host
        });
    }
}

} // namespace quesail::ui
