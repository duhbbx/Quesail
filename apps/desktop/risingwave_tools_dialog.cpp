// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "risingwave_tools_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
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

QLabel *makeTitle(const QString &text, QWidget *parent, int deltaPx = 1) {
    auto *l = new QLabel(text, parent);
    applyRelativeFont(l, deltaPx, true);
    return l;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *l = new QVBoxLayout(card);
    l->setContentsMargins(16, 14, 16, 14);
    l->setSpacing(10);
    if (!title.isEmpty()) l->addWidget(makeTitle(title, card));
    return l;
}

PushButton *makeBtn(const QString &text, QWidget *parent, const QString &objName = {}, bool primary = false) {
    auto *b = new PushButton(text, parent);
    if (!objName.isEmpty()) b->setObjectName(objName);
    if (primary) b->setProperty("primary", true);
    return b;
}

TextInput *makeField(const QString &ph, QWidget *parent, const QString &text = {}, const QString &objName = {}) {
    auto *e = new TextInput(parent);
    if (!objName.isEmpty()) e->setObjectName(objName);
    if (!ph.isEmpty()) e->setPlaceholderText(ph);
    if (!text.isEmpty()) e->setText(text);
    return e;
}

NumberInput *makeSpin(int lo, int hi, int val, QWidget *parent, const QString &objName = {}) {
    auto *s = new NumberInput(parent);
    if (!objName.isEmpty()) s->setObjectName(objName);
    s->setRange(lo, hi);
    s->setValue(val);
    return s;
}

Select *makeSelect(const QStringList &items, QWidget *parent, const QString &objName) {
    auto *s = new Select(parent);
    s->setObjectName(objName);
    for (int i = 0; i < int(items.size()); ++i) s->addItem(items.at(i), items.at(i));
    return s;
}

void setRow(QTableWidget *t, int r, const QStringList &vals) {
    for (int c = 0; c < int(vals.size()); ++c) {
        auto *item = new QTableWidgetItem(vals.at(c));
        item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        t->setItem(r, c, item);
    }
}

QString connSub(const ConnectionProfile &p) {
    const QString host = p.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : p.host.trimmed();
    const QString db = p.database.trimmed().isEmpty() ? QStringLiteral("dev") : p.database.trimmed();
    const QString name = p.name.trimmed().isEmpty() ? host : p.name.trimmed();
    const QString user = p.user.trimmed().isEmpty() ? trText(QStringLiteral("匿名")) : p.user.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4  ·  %5").arg(name, host).arg(p.port).arg(db, user);
}

QString yn(bool v) { return v ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")); }

void splitQualified(const QString &in, QString &schemaOut, QString &nameOut) {
    const QString t = in.trimmed();
    const int dot = t.indexOf(QLatin1Char('.'));
    schemaOut = dot > 0 ? t.left(dot).trimmed() : QStringLiteral("public");
    nameOut = dot > 0 ? t.mid(dot + 1).trimmed() : t;
}

void pickSelect(Select *sel, const QString &val) {
    if (!sel) return;
    const QString lo = val.trimmed().toLower();
    for (int i = 0; i < sel->count(); ++i) {
        if (sel->itemData(i).toString().toLower() == lo || sel->itemText(i).trimmed().toLower() == lo) {
            sel->setCurrentIndex(i);
            return;
        }
    }
}

} // namespace

RisingWaveToolsDialog::RisingWaveToolsDialog(const ConnectionProfile &profile, QWidget *parent,
                                             int initialTab, const QString &initialObject)
    : Dialog(parent), profile_(profile), isMaterialize_(risingWaveDbaIsMaterialize(profile)),
      initialObject_(initialObject.trimmed()) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("risingWaveDbaDialog"));
    setWindowTitle(isMaterialize_ ? trText(QStringLiteral("Materialize 流式工作台与 DBA 工具箱"))
                                  : trText(QStringLiteral("RisingWave 流式工作台与 DBA 工具箱")));
    resize(1080, 740);
    setMinimumSize(880, 600);
    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    if (initialTab >= 0 && pages_ && initialTab < pages_->count()) switchToPage(initialTab);
    setStatusMessage(trText(QStringLiteral("就绪")));
}

RisingWaveToolsDialog::~RisingWaveToolsDialog() {
    if (activeCancel_) activeCancel_->store(true);
}

void RisingWaveToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("rwDbaSidebar"));
    sidebar_->setFixedWidth(190);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("流式对象与血缘")),
        trText(QStringLiteral("Source / Sink / MV 向导")),
        trText(QStringLiteral("并行度与作业诊断")),
        trText(QStringLiteral("集群、状态与参数"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("rwDbaPages"));
    pages_->addWidget(buildCatalogAndLineagePage());
    pages_->addWidget(buildWizardsPage());
    pages_->addWidget(buildParallelismAndJobsPage());
    pages_->addWidget(buildClusterAndParamsPage());
    topLayout->addWidget(pages_, 1);
    attachClusterPagesToDbaDialog(sidebar_, pages_, profile_, [this](const QString &msg) { appendConsole(msg); });
    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    sidebar_->setCurrentRow(0);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{530, 145});
    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *RisingWaveToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *RisingWaveToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *RisingWaveToolsDialog::makeStyledTable(const QStringList &headers, const QVector<int> &widths,
                                                     const QString &objectName, QWidget *parent) {
    auto *t = new QTableWidget(0, int(headers.size()), parent);
    t->setObjectName(objectName);
    t->setHorizontalHeaderLabels(headers);
    t->setAlternatingRowColors(true);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setShowGrid(false);
    t->verticalHeader()->setVisible(false);
    t->verticalHeader()->setDefaultSectionSize(28);
    t->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i)
        if (widths.at(i) > 0) t->setColumnWidth(i, widths.at(i));
    return t;
}

QWidget *RisingWaveToolsDialog::buildHeaderCard() {
    auto *card = makeCard(this);
    auto *layout = new QHBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);
    auto *icon = new QLabel(card);
    icon->setFixedSize(28, 28);
    icon->setPixmap(databaseIcon(profile_.driver).pixmap(28, 28));
    layout->addWidget(icon);

    auto *col = new QVBoxLayout();
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(2);
    col->addWidget(makeTitle(isMaterialize_ ? trText(QStringLiteral("Materialize 流式工作台与 DBA 工具箱"))
                                            : trText(QStringLiteral("RisingWave 流式工作台与 DBA 工具箱")), card, 3));
    auto *sub = new QLabel(connSub(profile_), card);
    sub->setProperty("i18nSkip", true);
    sub->setProperty("muted", true);
    col->addWidget(sub);
    layout->addLayout(col, 1);

    engineBadge_ = makeBadgeLabel(isMaterialize_ ? QStringLiteral("Materialize") : QStringLiteral("RisingWave"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("rwDbaEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("rwDbaStatusBadge"));
    refreshHeaderBtn_ = makeBtn(trText(QStringLiteral("刷新目录")), card, QStringLiteral("rwDbaRefreshHeaderBtn"));
    busyButtons_.append(refreshHeaderBtn_);
    connect(refreshHeaderBtn_, &PushButton::clicked, this, [this] { onRefreshCatalog(); });
    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshHeaderBtn_);
    return card;
}

QWidget *RisingWaveToolsDialog::buildCatalogAndLineagePage() {
    auto *container = new QWidget(pages_);
    auto *page = new QVBoxLayout(container);
    page->setContentsMargins(0, 0, 4, 0);
    page->setSpacing(12);

    auto *catCard = makeCard(container);
    auto *cLayout = makeCardLayout(catCard, isMaterialize_ ? trText(QStringLiteral("流式对象目录 (mz_catalog)"))
                                                           : trText(QStringLiteral("流式对象目录 (rw_catalog)")));
    auto *cBar = new QHBoxLayout();
    catalogKindSelect_ = new Select(catCard);
    catalogKindSelect_->setObjectName(QStringLiteral("rwDbaCatalogKindSelect"));
    catalogKindSelect_->addItem(trText(QStringLiteral("全部关系")), int(RisingWaveCatalogKind::Relations));
    catalogKindSelect_->addItem(QStringLiteral("Sources"), int(RisingWaveCatalogKind::Sources));
    catalogKindSelect_->addItem(QStringLiteral("Materialized Views"), int(RisingWaveCatalogKind::MaterializedViews));
    catalogKindSelect_->addItem(QStringLiteral("Sinks"), int(RisingWaveCatalogKind::Sinks));
    catalogSchemaInput_ = makeField(trText(QStringLiteral("Schema 过滤（可选）")), catCard, {}, QStringLiteral("rwDbaCatalogSchemaInput"));
    auto *prevCat = makeBtn(trText(QStringLiteral("预览 SQL")), catCard, QStringLiteral("rwDbaPreviewCatalogBtn"));
    auto *loadCat = makeBtn(trText(QStringLiteral("加载目录")), catCard, QStringLiteral("rwDbaLoadCatalogBtn"), true);
    busyButtons_.append(loadCat);
    connect(prevCat, &PushButton::clicked, this, [this] { previewCatalogSql(); });
    connect(loadCat, &PushButton::clicked, this, [this] { onRefreshCatalog(); });
    cBar->addWidget(new QLabel(trText(QStringLiteral("类型")), catCard));
    cBar->addWidget(catalogKindSelect_); cBar->addWidget(catalogSchemaInput_, 1);
    cBar->addWidget(prevCat); cBar->addWidget(loadCat);
    cLayout->addLayout(cBar);

    catalogTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), QStringLiteral("Schema"), trText(QStringLiteral("名称")),
                    trText(QStringLiteral("类型")), trText(QStringLiteral("连接器")), trText(QStringLiteral("格式/模式")), trText(QStringLiteral("定义摘要"))},
        QVector<int>{64, 96, 150, 120, 100, 96, 220}, QStringLiteral("rwDbaCatalogTable"), catCard);
    catalogTable_->setMinimumHeight(150);
    connect(catalogTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        const auto *sItem = catalogTable_->item(row, 1), *nItem = catalogTable_->item(row, 2);
        if (!sItem || !nItem) return;
        if (lineageFocusInput_) lineageFocusInput_->setText(sItem->text().isEmpty() ? nItem->text() : sItem->text() + QLatin1Char('.') + nItem->text());
        if (parSchemaInput_) parSchemaInput_->setText(sItem->text());
        if (parNameInput_) parNameInput_->setText(nItem->text());
    });
    cLayout->addWidget(catalogTable_);
    page->addWidget(catCard);

    if (isMaterialize_) {
        auto *mzCard = makeCard(container);
        auto *mzLayout = makeCardLayout(mzCard, trText(QStringLiteral("Source 状态 (mz_introspection.mz_source_statuses)")));
        auto *mzBar = new QHBoxLayout();
        auto *loadMz = makeBtn(trText(QStringLiteral("刷新状态")), mzCard, QStringLiteral("rwDbaLoadMzSourceStatusBtn"));
        busyButtons_.append(loadMz);
        connect(loadMz, &PushButton::clicked, this, [this] { onLoadSourceStatuses(); });
        mzBar->addStretch(1); mzBar->addWidget(loadMz);
        mzLayout->addLayout(mzBar);
        mzSourceStatusTable_ = makeStyledTable(
            QStringList{QStringLiteral("ID"), trText(QStringLiteral("名称")), trText(QStringLiteral("类型")), trText(QStringLiteral("状态")), trText(QStringLiteral("错误信息"))},
            QVector<int>{80, 160, 110, 100, 260}, QStringLiteral("rwDbaMzSourceStatusTable"), mzCard);
        mzSourceStatusTable_->setMinimumHeight(110);
        mzLayout->addWidget(mzSourceStatusTable_);
        page->addWidget(mzCard);
    } else {
        auto *linCard = makeCard(container);
        auto *lLayout = makeCardLayout(linCard, trText(QStringLiteral("流式血缘 DAG (rw_catalog.rw_depend + Mermaid)")));
        auto *lBar = new QHBoxLayout();
        lineageFocusInput_ = makeField(trText(QStringLiteral("聚焦对象（如 public.mv_orders）")), linCard, initialObject_, QStringLiteral("rwDbaLineageFocusInput"));
        auto *prevLin = makeBtn(trText(QStringLiteral("预览 SQL")), linCard, QStringLiteral("rwDbaPreviewLineageBtn"));
        auto *loadLin = makeBtn(trText(QStringLiteral("解析血缘")), linCard, QStringLiteral("rwDbaLoadLineageBtn"), true);
        auto *copyMmd = makeBtn(trText(QStringLiteral("复制 Mermaid")), linCard, QStringLiteral("rwDbaCopyMermaidBtn"));
        busyButtons_.append(loadLin);
        connect(prevLin, &PushButton::clicked, this, [this] { previewLineageSql(); });
        connect(loadLin, &PushButton::clicked, this, [this] { onLoadLineage(); });
        connect(copyMmd, &PushButton::clicked, this, [this] {
            if (auto *cb = QApplication::clipboard()) cb->setText(mermaidOutput_ ? mermaidOutput_->toPlainText() : QString{});
            setStatusMessage(trText(QStringLiteral("已复制 Mermaid 血缘图")));
        });
        lBar->addWidget(lineageFocusInput_, 1); lBar->addWidget(prevLin); lBar->addWidget(loadLin); lBar->addWidget(copyMmd);
        lLayout->addLayout(lBar);
        lineageSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未加载流式依赖拓扑")), linCard);
        lineageSummaryLabel_->setObjectName(QStringLiteral("rwDbaLineageSummaryLabel"));
        lineageSummaryLabel_->setProperty("i18nSkip", true);
        lineageSummaryLabel_->setProperty("muted", true);
        lLayout->addWidget(lineageSummaryLabel_);
        lineageTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("上游对象")), trText(QStringLiteral("上游类型")), trText(QStringLiteral("下游对象")), trText(QStringLiteral("下游类型"))},
            QVector<int>{220, 120, 220, 120}, QStringLiteral("rwDbaLineageTable"), linCard);
        lineageTable_->setMinimumHeight(120);
        lLayout->addWidget(lineageTable_);
        mermaidOutput_ = new MultiLineInput(linCard);
        mermaidOutput_->setObjectName(QStringLiteral("rwDbaMermaidOutput"));
        mermaidOutput_->setReadOnly(true);
        mermaidOutput_->setProperty("i18nSkip", true);
        mermaidOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        mermaidOutput_->setMinimumHeight(110);
        lLayout->addWidget(mermaidOutput_);
        page->addWidget(linCard);
    }
    page->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *RisingWaveToolsDialog::buildWizardsPage() {
    auto *container = new QWidget(pages_);
    auto *page = new QVBoxLayout(container);
    page->setContentsMargins(0, 0, 4, 0);
    page->setSpacing(12);
    const QString initObj = initialObject_.isEmpty() ? QStringLiteral("public.mv_orders") : initialObject_;

    // Source wizard
    auto *srcCard = makeCard(container);
    auto *sLayout = makeCardLayout(srcCard, trText(QStringLiteral("Source 创建向导")));
    auto *sGrid = new QGridLayout();
    srcSchemaInput_ = makeField(QStringLiteral("public"), srcCard, QStringLiteral("public"), QStringLiteral("rwDbaSrcSchemaInput"));
    srcNameInput_ = makeField(QStringLiteral("src_events"), srcCard, QStringLiteral("src_events"), QStringLiteral("rwDbaSrcNameInput"));
    srcConnectorSelect_ = makeSelect(risingWaveDbaSupportedSourceConnectors(), srcCard, QStringLiteral("rwDbaSrcConnectorSelect"));
    srcFormatSelect_ = makeSelect(QStringList{QStringLiteral("PLAIN"), QStringLiteral("UPSERT"), QStringLiteral("DEBEZIUM"), QStringLiteral("MAXWELL"), QStringLiteral("CANAL")}, srcCard, QStringLiteral("rwDbaSrcFormatSelect"));
    srcEncodeSelect_ = makeSelect(QStringList{QStringLiteral("JSON"), QStringLiteral("AVRO"), QStringLiteral("PROTOBUF"), QStringLiteral("CSV"), QStringLiteral("BYTES")}, srcCard, QStringLiteral("rwDbaSrcEncodeSelect"));
    srcEndpointInput_ = makeField(QStringLiteral("localhost:9092"), srcCard, QStringLiteral("localhost:9092"), QStringLiteral("rwDbaSrcEndpointInput"));
    srcTopicInput_ = makeField(QStringLiteral("events"), srcCard, QStringLiteral("events"), QStringLiteral("rwDbaSrcTopicInput"));
    srcDbInput_ = makeField(trText(QStringLiteral("CDC 数据库")), srcCard, {}, QStringLiteral("rwDbaSrcDbInput"));
    srcUserInput_ = makeField(trText(QStringLiteral("CDC 用户名")), srcCard, {}, QStringLiteral("rwDbaSrcUserInput"));
    srcRegionInput_ = makeField(QStringLiteral("us-east-1"), srcCard, QStringLiteral("us-east-1"), QStringLiteral("rwDbaSrcRegionInput"));
    srcColumnsInput_ = makeField(QStringLiteral("id INT, event_time TIMESTAMPTZ, amount DOUBLE PRECISION"), srcCard, QStringLiteral("id INT, event_time TIMESTAMPTZ, amount DOUBLE PRECISION"), QStringLiteral("rwDbaSrcColumnsInput"));
    srcWatermarkColInput_ = makeField(QStringLiteral("event_time"), srcCard, {}, QStringLiteral("rwDbaSrcWatermarkColInput"));
    srcWatermarkDelayInput_ = makeField(QStringLiteral("5 seconds"), srcCard, QStringLiteral("5 seconds"), QStringLiteral("rwDbaSrcWatermarkDelayInput"));
    sGrid->addWidget(new QLabel(QStringLiteral("Schema"), srcCard), 0, 0); sGrid->addWidget(srcSchemaInput_, 0, 1);
    sGrid->addWidget(new QLabel(trText(QStringLiteral("名称")), srcCard), 0, 2); sGrid->addWidget(srcNameInput_, 0, 3);
    sGrid->addWidget(new QLabel(trText(QStringLiteral("连接器")), srcCard), 1, 0); sGrid->addWidget(srcConnectorSelect_, 1, 1);
    sGrid->addWidget(new QLabel(QStringLiteral("FORMAT / ENCODE"), srcCard), 1, 2);
    auto *fmtRow = new QHBoxLayout(); fmtRow->addWidget(srcFormatSelect_); fmtRow->addWidget(srcEncodeSelect_);
    sGrid->addLayout(fmtRow, 1, 3);
    sGrid->addWidget(new QLabel(QStringLiteral("Endpoint / Bucket"), srcCard), 2, 0); sGrid->addWidget(srcEndpointInput_, 2, 1);
    sGrid->addWidget(new QLabel(QStringLiteral("Topic / Table"), srcCard), 2, 2); sGrid->addWidget(srcTopicInput_, 2, 3);
    sGrid->addWidget(new QLabel(trText(QStringLiteral("库 / 用户 / Region")), srcCard), 3, 0);
    auto *cdcRow = new QHBoxLayout(); cdcRow->addWidget(srcDbInput_); cdcRow->addWidget(srcUserInput_); cdcRow->addWidget(srcRegionInput_);
    sGrid->addLayout(cdcRow, 3, 1, 1, 3);
    sGrid->addWidget(new QLabel(trText(QStringLiteral("列定义")), srcCard), 4, 0); sGrid->addWidget(srcColumnsInput_, 4, 1, 1, 3);
    sGrid->addWidget(new QLabel(QStringLiteral("WATERMARK"), srcCard), 5, 0);
    auto *wmRow = new QHBoxLayout(); wmRow->addWidget(srcWatermarkColInput_, 1); wmRow->addWidget(new QLabel(trText(QStringLiteral("延迟")), srcCard)); wmRow->addWidget(srcWatermarkDelayInput_);
    sGrid->addLayout(wmRow, 5, 1, 1, 3);
    sLayout->addLayout(sGrid);
    auto *sBtns = new QHBoxLayout();
    auto *prevSrc = makeBtn(trText(QStringLiteral("预览 Source SQL")), srcCard, QStringLiteral("rwDbaPreviewSourceBtn"));
    auto *execSrc = makeBtn(trText(QStringLiteral("执行创建 Source")), srcCard, QStringLiteral("rwDbaExecSourceBtn"), true);
    busyButtons_.append(execSrc);
    connect(prevSrc, &PushButton::clicked, this, [this] { previewSourceSql(); });
    connect(execSrc, &PushButton::clicked, this, [this] {
        try { onExecuteWizardSql(QStringLiteral("CREATE SOURCE"), risingWaveDbaBuildCreateSourceSql(currentSourceOptions())); }
        catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
    });
    sBtns->addStretch(1); sBtns->addWidget(prevSrc); sBtns->addWidget(execSrc);
    sLayout->addLayout(sBtns);
    page->addWidget(srcCard);

    // Sink wizard
    auto *sinkCard = makeCard(container);
    auto *kLayout = makeCardLayout(sinkCard, trText(QStringLiteral("Sink 创建向导")));
    auto *kGrid = new QGridLayout();
    sinkSchemaInput_ = makeField(QStringLiteral("public"), sinkCard, QStringLiteral("public"), QStringLiteral("rwDbaSinkSchemaInput"));
    sinkNameInput_ = makeField(QStringLiteral("sink_events"), sinkCard, QStringLiteral("sink_events"), QStringLiteral("rwDbaSinkNameInput"));
    sinkFromInput_ = makeField(QStringLiteral("public.mv_orders"), sinkCard, initObj, QStringLiteral("rwDbaSinkFromInput"));
    sinkConnectorSelect_ = makeSelect(risingWaveDbaSupportedSinkConnectors(), sinkCard, QStringLiteral("rwDbaSinkConnectorSelect"));
    sinkTypeSelect_ = makeSelect(QStringList{QStringLiteral("append-only"), QStringLiteral("upsert")}, sinkCard, QStringLiteral("rwDbaSinkTypeSelect"));
    sinkPkInput_ = makeField(trText(QStringLiteral("upsert 时必填，逗号分隔")), sinkCard, {}, QStringLiteral("rwDbaSinkPkInput"));
    sinkEndpointInput_ = makeField(QStringLiteral("localhost:9092"), sinkCard, QStringLiteral("localhost:9092"), QStringLiteral("rwDbaSinkEndpointInput"));
    sinkTargetInput_ = makeField(QStringLiteral("sink-events"), sinkCard, QStringLiteral("sink-events"), QStringLiteral("rwDbaSinkTargetInput"));
    sinkDbInput_ = makeField(trText(QStringLiteral("目标数据库（可选）")), sinkCard, {}, QStringLiteral("rwDbaSinkDbInput"));
    sinkUserInput_ = makeField(trText(QStringLiteral("用户名（可选）")), sinkCard, {}, QStringLiteral("rwDbaSinkUserInput"));
    kGrid->addWidget(new QLabel(QStringLiteral("Schema"), sinkCard), 0, 0); kGrid->addWidget(sinkSchemaInput_, 0, 1);
    kGrid->addWidget(new QLabel(trText(QStringLiteral("名称")), sinkCard), 0, 2); kGrid->addWidget(sinkNameInput_, 0, 3);
    kGrid->addWidget(new QLabel(trText(QStringLiteral("来源对象")), sinkCard), 1, 0); kGrid->addWidget(sinkFromInput_, 1, 1);
    kGrid->addWidget(new QLabel(trText(QStringLiteral("连接器")), sinkCard), 1, 2); kGrid->addWidget(sinkConnectorSelect_, 1, 3);
    kGrid->addWidget(new QLabel(QStringLiteral("type"), sinkCard), 2, 0); kGrid->addWidget(sinkTypeSelect_, 2, 1);
    kGrid->addWidget(new QLabel(QStringLiteral("primary_key"), sinkCard), 2, 2); kGrid->addWidget(sinkPkInput_, 2, 3);
    kGrid->addWidget(new QLabel(QStringLiteral("Endpoint / URL"), sinkCard), 3, 0); kGrid->addWidget(sinkEndpointInput_, 3, 1);
    kGrid->addWidget(new QLabel(QStringLiteral("Topic / Table"), sinkCard), 3, 2); kGrid->addWidget(sinkTargetInput_, 3, 3);
    kGrid->addWidget(new QLabel(trText(QStringLiteral("库 / 用户")), sinkCard), 4, 0); kGrid->addWidget(sinkDbInput_, 4, 1); kGrid->addWidget(sinkUserInput_, 4, 2, 1, 2);
    kLayout->addLayout(kGrid);
    auto *kBtns = new QHBoxLayout();
    auto *prevSink = makeBtn(trText(QStringLiteral("预览 Sink SQL")), sinkCard, QStringLiteral("rwDbaPreviewSinkBtn"));
    auto *execSink = makeBtn(trText(QStringLiteral("执行创建 Sink")), sinkCard, QStringLiteral("rwDbaExecSinkBtn"), true);
    busyButtons_.append(execSink);
    connect(prevSink, &PushButton::clicked, this, [this] { previewSinkSql(); });
    connect(execSink, &PushButton::clicked, this, [this] {
        try { onExecuteWizardSql(QStringLiteral("CREATE SINK"), risingWaveDbaBuildCreateSinkSql(currentSinkOptions())); }
        catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
    });
    kBtns->addStretch(1); kBtns->addWidget(prevSink); kBtns->addWidget(execSink);
    kLayout->addLayout(kBtns);
    page->addWidget(sinkCard);

    // MV wizard
    auto *mvCard = makeCard(container);
    auto *mLayout = makeCardLayout(mvCard, trText(QStringLiteral("Materialized View 窗口聚合向导")));
    auto *mGrid = new QGridLayout();
    mvSchemaInput_ = makeField(QStringLiteral("public"), mvCard, QStringLiteral("public"), QStringLiteral("rwDbaMvSchemaInput"));
    mvNameInput_ = makeField(QStringLiteral("mv_event_stats"), mvCard, QStringLiteral("mv_event_stats"), QStringLiteral("rwDbaMvNameInput"));
    mvSourceInput_ = makeField(QStringLiteral("public.src_events"), mvCard, initialObject_.isEmpty() ? QStringLiteral("public.src_events") : initialObject_, QStringLiteral("rwDbaMvSourceInput"));
    mvTimeColInput_ = makeField(QStringLiteral("event_time"), mvCard, QStringLiteral("event_time"), QStringLiteral("rwDbaMvTimeColInput"));
    mvWindowSelect_ = new Select(mvCard);
    mvWindowSelect_->setObjectName(QStringLiteral("rwDbaMvWindowSelect"));
    mvWindowSelect_->addItem(QStringLiteral("TUMBLE"), int(RisingWaveWindowKind::Tumble));
    mvWindowSelect_->addItem(QStringLiteral("HOP"), int(RisingWaveWindowKind::Hop));
    mvWindowSelect_->addItem(trText(QStringLiteral("无窗口")), int(RisingWaveWindowKind::None));
    mvWindowSizeInput_ = makeField(QStringLiteral("1 minute"), mvCard, QStringLiteral("1 minute"), QStringLiteral("rwDbaMvWindowSizeInput"));
    mvSlideInput_ = makeField(QStringLiteral("10 seconds"), mvCard, QStringLiteral("10 seconds"), QStringLiteral("rwDbaMvSlideInput"));
    mvGroupByInput_ = makeField(trText(QStringLiteral("可选，如 region, category")), mvCard, {}, QStringLiteral("rwDbaMvGroupByInput"));
    mvAggInput_ = makeField(QStringLiteral("COUNT(*) AS cnt, SUM(amount) AS total_amount"), mvCard, QStringLiteral("COUNT(*) AS cnt, SUM(amount) AS total_amount"), QStringLiteral("rwDbaMvAggInput"));
    mGrid->addWidget(new QLabel(QStringLiteral("Schema"), mvCard), 0, 0); mGrid->addWidget(mvSchemaInput_, 0, 1);
    mGrid->addWidget(new QLabel(trText(QStringLiteral("名称")), mvCard), 0, 2); mGrid->addWidget(mvNameInput_, 0, 3);
    mGrid->addWidget(new QLabel(trText(QStringLiteral("来源对象")), mvCard), 1, 0); mGrid->addWidget(mvSourceInput_, 1, 1);
    mGrid->addWidget(new QLabel(trText(QStringLiteral("时间列")), mvCard), 1, 2); mGrid->addWidget(mvTimeColInput_, 1, 3);
    mGrid->addWidget(new QLabel(trText(QStringLiteral("窗口类型")), mvCard), 2, 0); mGrid->addWidget(mvWindowSelect_, 2, 1);
    mGrid->addWidget(new QLabel(trText(QStringLiteral("窗口 / 步长")), mvCard), 2, 2);
    auto *winRow = new QHBoxLayout(); winRow->addWidget(mvWindowSizeInput_); winRow->addWidget(mvSlideInput_);
    mGrid->addLayout(winRow, 2, 3);
    mGrid->addWidget(new QLabel(QStringLiteral("GROUP BY"), mvCard), 3, 0); mGrid->addWidget(mvGroupByInput_, 3, 1, 1, 3);
    mGrid->addWidget(new QLabel(trText(QStringLiteral("聚合表达式")), mvCard), 4, 0); mGrid->addWidget(mvAggInput_, 4, 1, 1, 3);
    mLayout->addLayout(mGrid);
    auto *mBtns = new QHBoxLayout();
    auto *prevMv = makeBtn(trText(QStringLiteral("预览 MV SQL")), mvCard, QStringLiteral("rwDbaPreviewMvBtn"));
    auto *execMv = makeBtn(trText(QStringLiteral("执行创建 MV")), mvCard, QStringLiteral("rwDbaExecMvBtn"), true);
    busyButtons_.append(execMv);
    connect(prevMv, &PushButton::clicked, this, [this] { previewMvSql(); });
    connect(execMv, &PushButton::clicked, this, [this] {
        try { onExecuteWizardSql(QStringLiteral("CREATE MATERIALIZED VIEW"), risingWaveDbaBuildCreateMvSql(currentMvOptions())); }
        catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
    });
    mBtns->addStretch(1); mBtns->addWidget(prevMv); mBtns->addWidget(execMv);
    mLayout->addLayout(mBtns);
    page->addWidget(mvCard);
    page->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *RisingWaveToolsDialog::buildParallelismAndJobsPage() {
    auto *container = new QWidget(pages_);
    auto *page = new QVBoxLayout(container);
    page->setContentsMargins(0, 0, 4, 0);
    page->setSpacing(12);

    auto *jobCard = makeCard(container);
    auto *jLayout = makeCardLayout(jobCard, trText(QStringLiteral("DDL 与 Backfill 作业监控 (SHOW JOBS / rw_ddl_progress)")));
    auto *jBar = new QHBoxLayout();
    cancelJobIdInput_ = makeField(trText(QStringLiteral("作业 ID")), jobCard, {}, QStringLiteral("rwDbaCancelJobIdInput"));
    auto *prevJobs = makeBtn(trText(QStringLiteral("预览查询")), jobCard, QStringLiteral("rwDbaPreviewJobsBtn"));
    auto *loadJobs = makeBtn(trText(QStringLiteral("刷新作业")), jobCard, QStringLiteral("rwDbaLoadJobsBtn"), true);
    auto *prevCancel = makeBtn(trText(QStringLiteral("预览取消")), jobCard, QStringLiteral("rwDbaPreviewCancelJobBtn"));
    auto *cancelJob = makeBtn(trText(QStringLiteral("取消作业")), jobCard, QStringLiteral("rwDbaCancelJobBtn"));
    busyButtons_ << loadJobs << cancelJob;
    connect(prevJobs, &PushButton::clicked, this, [this] { previewJobsSql(); });
    connect(loadJobs, &PushButton::clicked, this, [this] { onLoadJobs(); });
    connect(prevCancel, &PushButton::clicked, this, [this] { previewCancelJobSql(); });
    connect(cancelJob, &PushButton::clicked, this, [this] { onCancelJob(); });
    jBar->addWidget(prevJobs); jBar->addWidget(loadJobs); jBar->addStretch(1);
    jBar->addWidget(cancelJobIdInput_); jBar->addWidget(prevCancel); jBar->addWidget(cancelJob);
    jLayout->addLayout(jBar);
    jobsTable_ = makeStyledTable(
        QStringList{QStringLiteral("DDL ID"), trText(QStringLiteral("进度")), trText(QStringLiteral("初始化时间")), trText(QStringLiteral("DDL 语句"))},
        QVector<int>{90, 110, 160, 380}, QStringLiteral("rwDbaJobsTable"), jobCard);
    jobsTable_->setMinimumHeight(130);
    connect(jobsTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (auto *item = jobsTable_->item(row, 0)) cancelJobIdInput_->setText(item->text());
    });
    jLayout->addWidget(jobsTable_);
    page->addWidget(jobCard);

    auto *parCard = makeCard(container);
    auto *pLayout = makeCardLayout(parCard, trText(QStringLiteral("在线并行度调整 (ALTER SET PARALLELISM)")));
    auto *pRow = new QHBoxLayout();
    parKindSelect_ = makeSelect(QStringList{QStringLiteral("MATERIALIZED VIEW"), QStringLiteral("SOURCE"), QStringLiteral("SINK"), QStringLiteral("TABLE"), QStringLiteral("INDEX")}, parCard, QStringLiteral("rwDbaParKindSelect"));
    QString initSchema = QStringLiteral("public"), initName;
    if (!initialObject_.isEmpty()) splitQualified(initialObject_, initSchema, initName);
    parSchemaInput_ = makeField(QStringLiteral("public"), parCard, initSchema, QStringLiteral("rwDbaParSchemaInput"));
    parNameInput_ = makeField(QStringLiteral("mv_orders"), parCard, initName, QStringLiteral("rwDbaParNameInput"));
    parModeSelect_ = makeSelect(QStringList{QStringLiteral("FIXED"), QStringLiteral("ADAPTIVE")}, parCard, QStringLiteral("rwDbaParModeSelect"));
    parFixedSpin_ = makeSpin(1, 4096, 4, parCard, QStringLiteral("rwDbaParFixedSpin"));
    auto *prevPar = makeBtn(trText(QStringLiteral("预览 SQL")), parCard, QStringLiteral("rwDbaPreviewParBtn"));
    auto *applyPar = makeBtn(trText(QStringLiteral("应用并行度")), parCard, QStringLiteral("rwDbaApplyParBtn"), true);
    busyButtons_.append(applyPar);
    connect(prevPar, &PushButton::clicked, this, [this] { previewParallelismSql(); });
    connect(applyPar, &PushButton::clicked, this, [this] { onApplyParallelism(); });
    pRow->addWidget(parKindSelect_); pRow->addWidget(parSchemaInput_); pRow->addWidget(parNameInput_, 1);
    pRow->addWidget(parModeSelect_); pRow->addWidget(parFixedSpin_); pRow->addWidget(prevPar); pRow->addWidget(applyPar);
    pLayout->addLayout(pRow);
    page->addWidget(parCard);

    auto *fragCard = makeCard(container);
    auto *fLayout = makeCardLayout(fragCard, trText(QStringLiteral("Fragment 与 Actor 分布 (rw_fragments / rw_actors)")));
    auto *fBar = new QHBoxLayout();
    fragmentFilterInput_ = makeField(trText(QStringLiteral("对象名过滤（可选）")), fragCard, {}, QStringLiteral("rwDbaFragmentFilterInput"));
    auto *prevFrag = makeBtn(trText(QStringLiteral("预览 SQL")), fragCard, QStringLiteral("rwDbaPreviewFragBtn"));
    auto *loadFrag = makeBtn(trText(QStringLiteral("加载 Fragments")), fragCard, QStringLiteral("rwDbaLoadFragBtn"));
    actorFragmentIdSpin_ = makeSpin(0, 100000000, 0, fragCard, QStringLiteral("rwDbaActorFragSpin"));
    auto *loadAct = makeBtn(trText(QStringLiteral("加载 Actors")), fragCard, QStringLiteral("rwDbaLoadActorsBtn"));
    busyButtons_ << loadFrag << loadAct;
    connect(prevFrag, &PushButton::clicked, this, [this] { previewFragmentsSql(); });
    connect(loadFrag, &PushButton::clicked, this, [this] { onLoadFragments(); });
    connect(loadAct, &PushButton::clicked, this, [this] { onLoadActors(); });
    fBar->addWidget(fragmentFilterInput_, 1); fBar->addWidget(prevFrag); fBar->addWidget(loadFrag);
    fBar->addWidget(new QLabel(QStringLiteral("Fragment ID"), fragCard)); fBar->addWidget(actorFragmentIdSpin_); fBar->addWidget(loadAct);
    fLayout->addLayout(fBar);
    fragmentsTable_ = makeStyledTable(
        QStringList{QStringLiteral("Fragment ID"), QStringLiteral("Table ID"), trText(QStringLiteral("关系对象")),
                    trText(QStringLiteral("分布类型")), trText(QStringLiteral("并行度")), QStringLiteral("Actors"), trText(QStringLiteral("状态表 ID"))},
        QVector<int>{88, 76, 170, 100, 68, 64, 150}, QStringLiteral("rwDbaFragmentsTable"), fragCard);
    fragmentsTable_->setMinimumHeight(140);
    connect(fragmentsTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (auto *item = fragmentsTable_->item(row, 0)) actorFragmentIdSpin_->setValue(item->text().toInt());
    });
    fLayout->addWidget(fragmentsTable_);
    actorsTable_ = makeStyledTable(
        QStringList{QStringLiteral("Actor ID"), QStringLiteral("Fragment ID"), QStringLiteral("Worker ID"), trText(QStringLiteral("状态")), QStringLiteral("VNode Bitmap")},
        QVector<int>{90, 96, 86, 100, 260}, QStringLiteral("rwDbaActorsTable"), fragCard);
    actorsTable_->setMinimumHeight(110);
    fLayout->addWidget(actorsTable_);
    page->addWidget(fragCard);
    page->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *RisingWaveToolsDialog::buildClusterAndParamsPage() {
    auto *container = new QWidget(pages_);
    auto *page = new QVBoxLayout(container);
    page->setContentsMargins(0, 0, 4, 0);
    page->setSpacing(12);

    auto *nodeCard = makeCard(container);
    auto *nLayout = makeCardLayout(nodeCard, isMaterialize_ ? trText(QStringLiteral("集群与副本 (mz_clusters / mz_cluster_replicas)"))
                                                            : trText(QStringLiteral("Worker 节点 (rw_catalog.rw_worker_nodes)")));
    auto *nBar = new QHBoxLayout();
    auto *prevNode = makeBtn(trText(QStringLiteral("预览 SQL")), nodeCard, QStringLiteral("rwDbaPreviewWorkersBtn"));
    auto *loadNode = makeBtn(trText(QStringLiteral("刷新节点")), nodeCard, QStringLiteral("rwDbaLoadWorkersBtn"), true);
    busyButtons_.append(loadNode);
    connect(prevNode, &PushButton::clicked, this, [this] { previewWorkersSql(); });
    connect(loadNode, &PushButton::clicked, this, [this] { onLoadWorkersOrClusters(); });
    nBar->addStretch(1); nBar->addWidget(prevNode); nBar->addWidget(loadNode);
    nLayout->addLayout(nBar);
    if (isMaterialize_) {
        mzClustersTable_ = makeStyledTable(QStringList{QStringLiteral("ID"), trText(QStringLiteral("集群名")), trText(QStringLiteral("托管")), QStringLiteral("Owner")}, QVector<int>{90, 180, 90, 120}, QStringLiteral("rwDbaMzClustersTable"), nodeCard);
        mzReplicasTable_ = makeStyledTable(QStringList{trText(QStringLiteral("集群")), trText(QStringLiteral("副本")), trText(QStringLiteral("规格")), trText(QStringLiteral("状态"))}, QVector<int>{160, 160, 120, 120}, QStringLiteral("rwDbaMzReplicasTable"), nodeCard);
        mzClustersTable_->setMinimumHeight(100); mzReplicasTable_->setMinimumHeight(110);
        nLayout->addWidget(mzClustersTable_); nLayout->addWidget(mzReplicasTable_);
    } else {
        workersTable_ = makeStyledTable(
            QStringList{QStringLiteral("ID"), QStringLiteral("Host"), QStringLiteral("Port"), trText(QStringLiteral("类型")),
                        trText(QStringLiteral("状态")), trText(QStringLiteral("并行度")), trText(QStringLiteral("流计算")), trText(QStringLiteral("服务")), trText(QStringLiteral("不可调度"))},
            QVector<int>{56, 150, 68, 100, 90, 66, 62, 56, 72}, QStringLiteral("rwDbaWorkersTable"), nodeCard);
        workersTable_->setMinimumHeight(130);
        nLayout->addWidget(workersTable_);
    }
    page->addWidget(nodeCard);

    auto *intCard = makeCard(container);
    auto *iLayout = makeCardLayout(intCard, trText(QStringLiteral("内部状态表 (rw_catalog.rw_internal_tables)")));
    auto *iBar = new QHBoxLayout();
    internalFilterInput_ = makeField(trText(QStringLiteral("表名过滤（可选）")), intCard, {}, QStringLiteral("rwDbaInternalFilterInput"));
    auto *prevInt = makeBtn(trText(QStringLiteral("预览 SQL")), intCard, QStringLiteral("rwDbaPreviewInternalBtn"));
    auto *loadInt = makeBtn(trText(QStringLiteral("加载状态表")), intCard, QStringLiteral("rwDbaLoadInternalBtn"));
    busyButtons_.append(loadInt);
    connect(prevInt, &PushButton::clicked, this, [this] { previewInternalTablesSql(); });
    connect(loadInt, &PushButton::clicked, this, [this] { onLoadInternalTables(); });
    iBar->addWidget(internalFilterInput_, 1); iBar->addWidget(prevInt); iBar->addWidget(loadInt);
    iLayout->addLayout(iBar);
    internalTablesTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), QStringLiteral("Schema"), trText(QStringLiteral("状态表名")), QStringLiteral("Job ID"), trText(QStringLiteral("所属作业")), trText(QStringLiteral("分布键")), trText(QStringLiteral("主键索引"))},
        QVector<int>{68, 90, 190, 72, 150, 110, 100}, QStringLiteral("rwDbaInternalTablesTable"), intCard);
    internalTablesTable_->setMinimumHeight(120);
    iLayout->addWidget(internalTablesTable_);
    page->addWidget(intCard);

    auto *paramCard = makeCard(container);
    auto *pmLayout = makeCardLayout(paramCard, trText(QStringLiteral("系统参数与运维指令 (SHOW PARAMETERS / FLUSH / RECOVER)")));
    auto *pmBar = new QHBoxLayout();
    auto *prevPm = makeBtn(trText(QStringLiteral("预览参数查询")), paramCard, QStringLiteral("rwDbaPreviewParamsBtn"));
    auto *loadPm = makeBtn(trText(QStringLiteral("读取参数")), paramCard, QStringLiteral("rwDbaLoadParamsBtn"));
    auto *flushBtn = makeBtn(QStringLiteral("FLUSH"), paramCard, QStringLiteral("rwDbaFlushBtn"));
    auto *recoverBtn = makeBtn(QStringLiteral("RECOVER"), paramCard, QStringLiteral("rwDbaRecoverBtn"));
    busyButtons_ << loadPm << flushBtn << recoverBtn;
    connect(prevPm, &PushButton::clicked, this, [this] { previewParametersSql(); });
    connect(loadPm, &PushButton::clicked, this, [this] { onLoadParameters(); });
    connect(flushBtn, &PushButton::clicked, this, [this] { onRunClusterAction(QStringLiteral("FLUSH"), risingWaveDbaBuildFlushSql()); });
    connect(recoverBtn, &PushButton::clicked, this, [this] { onRunClusterAction(QStringLiteral("RECOVER"), risingWaveDbaBuildRecoverSql()); });
    pmBar->addWidget(prevPm); pmBar->addWidget(loadPm); pmBar->addStretch(1); pmBar->addWidget(flushBtn); pmBar->addWidget(recoverBtn);
    pmLayout->addLayout(pmBar);
    paramsTable_ = makeStyledTable(QStringList{trText(QStringLiteral("参数名")), trText(QStringLiteral("当前值")), trText(QStringLiteral("可动态修改"))}, QVector<int>{260, 220, 100}, QStringLiteral("rwDbaParamsTable"), paramCard);
    paramsTable_->setMinimumHeight(130);
    connect(paramsTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (auto *k = paramsTable_->item(row, 0)) paramKeyInput_->setText(k->text());
        if (auto *v = paramsTable_->item(row, 1)) paramValueInput_->setText(v->text());
    });
    pmLayout->addWidget(paramsTable_);
    auto *setRow = new QHBoxLayout();
    paramKeyInput_ = makeField(trText(QStringLiteral("参数名，如 barrier_interval_ms")), paramCard, {}, QStringLiteral("rwDbaParamKeyInput"));
    paramValueInput_ = makeField(trText(QStringLiteral("新值")), paramCard, {}, QStringLiteral("rwDbaParamValueInput"));
    auto *prevSet = makeBtn(trText(QStringLiteral("预览修改")), paramCard, QStringLiteral("rwDbaPreviewAlterParamBtn"));
    auto *applySet = makeBtn(trText(QStringLiteral("应用参数")), paramCard, QStringLiteral("rwDbaApplyParamBtn"), true);
    busyButtons_.append(applySet);
    connect(prevSet, &PushButton::clicked, this, [this] { previewAlterParamSql(); });
    connect(applySet, &PushButton::clicked, this, [this] { onApplyParameter(); });
    setRow->addWidget(paramKeyInput_, 1); setRow->addWidget(paramValueInput_, 1); setRow->addWidget(prevSet); setRow->addWidget(applySet);
    pmLayout->addLayout(setRow);
    page->addWidget(paramCard);

    auto *sessCard = makeCard(container);
    auto *ssLayout = makeCardLayout(sessCard, trText(QStringLiteral("活跃会话 (pg_stat_activity)")));
    auto *ssBar = new QHBoxLayout();
    sessionsActiveCheck_ = new CheckBox(trText(QStringLiteral("仅 active 会话")), sessCard);
    auto *prevSs = makeBtn(trText(QStringLiteral("预览 SQL")), sessCard, QStringLiteral("rwDbaPreviewSessionsBtn"));
    auto *loadSs = makeBtn(trText(QStringLiteral("刷新会话")), sessCard, QStringLiteral("rwDbaLoadSessionsBtn"));
    busyButtons_.append(loadSs);
    connect(prevSs, &PushButton::clicked, this, [this] { previewSessionsSql(); });
    connect(loadSs, &PushButton::clicked, this, [this] { onLoadSessions(); });
    ssBar->addWidget(sessionsActiveCheck_); ssBar->addStretch(1); ssBar->addWidget(prevSs); ssBar->addWidget(loadSs);
    ssLayout->addLayout(ssBar);
    sessionsTable_ = makeStyledTable(
        QStringList{QStringLiteral("PID"), trText(QStringLiteral("用户")), trText(QStringLiteral("数据库")), trText(QStringLiteral("客户端")), trText(QStringLiteral("状态")), trText(QStringLiteral("等待事件")), trText(QStringLiteral("查询语句"))},
        QVector<int>{68, 90, 90, 120, 80, 100, 260}, QStringLiteral("rwDbaSessionsTable"), sessCard);
    sessionsTable_->setMinimumHeight(110);
    ssLayout->addWidget(sessionsTable_);
    page->addWidget(sessCard);
    page->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *RisingWaveToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);
    auto *hdr = new QHBoxLayout();
    hdr->addWidget(makeTitle(trText(QStringLiteral("执行日志与 SQL 预览")), card, 0));
    auto *copyBtn = makeBtn(trText(QStringLiteral("复制")), card);
    auto *clearBtn = makeBtn(trText(QStringLiteral("清空")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard()) cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    hdr->addStretch(1); hdr->addWidget(copyBtn); hdr->addWidget(clearBtn);
    layout->addLayout(hdr);
    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("rwDbaConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *RisingWaveToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("rwDbaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    cancelBtn_ = makeBtn(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    closeBtn_ = makeBtn(trText(QStringLiteral("关闭")), bar);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(footerStatus_, 1); layout->addWidget(cancelBtn_); layout->addWidget(closeBtn_);
    return bar;
}

void RisingWaveToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (QFrame *c = cards_.at(i)) {
            styleCardPanel(c);
            if (auto *st = c->style()) { st->unpolish(c); st->polish(c); }
            c->update();
        }
    }
}

void RisingWaveToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int RisingWaveToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString RisingWaveToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void RisingWaveToolsDialog::setSourceFormValues(const QString &schema, const QString &name, const QString &connector,
                                                const QString &format, const QString &encode, const QString &endpoint,
                                                const QString &topicOrTable, const QString &watermarkColumn, const QString &watermarkDelay) {
    if (srcSchemaInput_) srcSchemaInput_->setText(schema);
    if (srcNameInput_) srcNameInput_->setText(name);
    pickSelect(srcConnectorSelect_, connector); pickSelect(srcFormatSelect_, format); pickSelect(srcEncodeSelect_, encode);
    if (srcEndpointInput_) srcEndpointInput_->setText(endpoint);
    if (srcTopicInput_) srcTopicInput_->setText(topicOrTable);
    if (srcWatermarkColInput_) srcWatermarkColInput_->setText(watermarkColumn);
    if (srcWatermarkDelayInput_) srcWatermarkDelayInput_->setText(watermarkDelay);
}

void RisingWaveToolsDialog::setSinkFormValues(const QString &schema, const QString &name, const QString &fromObject,
                                              const QString &connector, const QString &sinkType, const QString &primaryKey,
                                              const QString &endpoint, const QString &target) {
    if (sinkSchemaInput_) sinkSchemaInput_->setText(schema);
    if (sinkNameInput_) sinkNameInput_->setText(name);
    if (sinkFromInput_) sinkFromInput_->setText(fromObject);
    pickSelect(sinkConnectorSelect_, connector); pickSelect(sinkTypeSelect_, sinkType);
    if (sinkPkInput_) sinkPkInput_->setText(primaryKey);
    if (sinkEndpointInput_) sinkEndpointInput_->setText(endpoint);
    if (sinkTargetInput_) sinkTargetInput_->setText(target);
}

void RisingWaveToolsDialog::setMvFormValues(const QString &schema, const QString &name, const QString &sourceObject,
                                            const QString &timeColumn, RisingWaveWindowKind windowKind, const QString &windowSize,
                                            const QString &slideInterval, const QString &groupByColumns, const QString &aggregations) {
    if (mvSchemaInput_) mvSchemaInput_->setText(schema);
    if (mvNameInput_) mvNameInput_->setText(name);
    if (mvSourceInput_) mvSourceInput_->setText(sourceObject);
    if (mvTimeColInput_) mvTimeColInput_->setText(timeColumn);
    if (mvWindowSelect_) { const int i = mvWindowSelect_->findData(int(windowKind)); if (i >= 0) mvWindowSelect_->setCurrentIndex(i); }
    if (mvWindowSizeInput_) mvWindowSizeInput_->setText(windowSize);
    if (mvSlideInput_) mvSlideInput_->setText(slideInterval);
    if (mvGroupByInput_) mvGroupByInput_->setText(groupByColumns);
    if (mvAggInput_) mvAggInput_->setText(aggregations);
}

void RisingWaveToolsDialog::setParallelismFormValues(const QString &objectKind, const QString &schema,
                                                     const QString &objectName, const QString &mode, int fixedValue) {
    pickSelect(parKindSelect_, objectKind);
    if (parSchemaInput_) parSchemaInput_->setText(schema);
    if (parNameInput_) parNameInput_->setText(objectName);
    pickSelect(parModeSelect_, mode);
    if (parFixedSpin_) parFixedSpin_->setValue(fixedValue);
}

void RisingWaveToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_) return;
    if (!consoleOutput_->toPlainText().isEmpty()) consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void RisingWaveToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) { footerStatus_->setText(text); setStatusLabelTone(footerStatus_, tone); }
}

void RisingWaveToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_) return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) { st->unpolish(statusBadge_); st->polish(statusBadge_); }
}

void RisingWaveToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    for (int i = 0; i < int(busyButtons_.size()); ++i)
        if (busyButtons_.at(i)) busyButtons_.at(i)->setEnabled(!busy);
    if (busy) { setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning")); if (!message.isEmpty()) setStatusMessage(message); }
}

void RisingWaveToolsDialog::cancelActiveTask() {
    if (activeCancel_) { activeCancel_->store(true); setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning")); }
}

void RisingWaveToolsDialog::startWorker(const QString &taskLabel,
                                        std::function<void(const Cancellation &, QPointer<RisingWaveToolsDialog>)> task) {
    if (busy_) { setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning")); return; }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<RisingWaveToolsDialog> self(this);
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

void RisingWaveToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void RisingWaveToolsDialog::runFetchSql(const QString &taskLabel, const QString &title, const QString &sql,
                                        int maxRows, std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(title, sql));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 2000)), 8 * 1024 * 1024, 65536};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<RisingWaveToolsDialog> self) mutable {
        const QueryResult res = risingWaveDbaExecuteQuery(prof, sql, cancel, limits);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (self.isNull()) return;
            if (res.cancelled) {
                const QString msg = trText(QStringLiteral("操作已取消"));
                self->appendConsole(msg); self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default")); self->setStatusMessage(msg);
            } else if (!res.error.isEmpty()) { self->finishWorkerWithError(res.error); return; }
            else if (onSuccess) onSuccess(res);
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void RisingWaveToolsDialog::previewSqlText(const QString &title, const QString &sql, const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(title, sql));
    setStatusMessage(statusMsg);
}

RisingWaveSourceOptions RisingWaveToolsDialog::currentSourceOptions() const {
    RisingWaveSourceOptions o;
    o.schema = srcSchemaInput_ ? srcSchemaInput_->text().trimmed() : QStringLiteral("public");
    o.name = srcNameInput_ ? srcNameInput_->text().trimmed() : QString{};
    o.connector = srcConnectorSelect_ ? srcConnectorSelect_->currentData().toString() : QStringLiteral("kafka");
    o.format = srcFormatSelect_ ? srcFormatSelect_->currentText() : QStringLiteral("PLAIN");
    o.encode = srcEncodeSelect_ ? srcEncodeSelect_->currentText() : QStringLiteral("JSON");
    o.endpoint = srcEndpointInput_ ? srcEndpointInput_->text().trimmed() : QString{};
    o.topicOrTable = srcTopicInput_ ? srcTopicInput_->text().trimmed() : QString{};
    o.databaseName = srcDbInput_ ? srcDbInput_->text().trimmed() : QString{};
    o.user = srcUserInput_ ? srcUserInput_->text().trimmed() : QString{};
    o.region = srcRegionInput_ ? srcRegionInput_->text().trimmed() : QString{};
    o.columnsSpec = srcColumnsInput_ ? srcColumnsInput_->text().trimmed() : QString{};
    o.watermarkColumn = srcWatermarkColInput_ ? srcWatermarkColInput_->text().trimmed() : QString{};
    o.watermarkDelay = srcWatermarkDelayInput_ ? srcWatermarkDelayInput_->text().trimmed() : QString{};
    return o;
}

RisingWaveSinkOptions RisingWaveToolsDialog::currentSinkOptions() const {
    RisingWaveSinkOptions o;
    o.schema = sinkSchemaInput_ ? sinkSchemaInput_->text().trimmed() : QStringLiteral("public");
    o.name = sinkNameInput_ ? sinkNameInput_->text().trimmed() : QString{};
    o.fromObject = sinkFromInput_ ? sinkFromInput_->text().trimmed() : QString{};
    o.connector = sinkConnectorSelect_ ? sinkConnectorSelect_->currentData().toString() : QStringLiteral("kafka");
    o.sinkType = sinkTypeSelect_ ? sinkTypeSelect_->currentText() : QStringLiteral("append-only");
    o.primaryKey = sinkPkInput_ ? sinkPkInput_->text().trimmed() : QString{};
    o.endpoint = sinkEndpointInput_ ? sinkEndpointInput_->text().trimmed() : QString{};
    o.target = sinkTargetInput_ ? sinkTargetInput_->text().trimmed() : QString{};
    o.databaseName = sinkDbInput_ ? sinkDbInput_->text().trimmed() : QString{};
    o.user = sinkUserInput_ ? sinkUserInput_->text().trimmed() : QString{};
    return o;
}

RisingWaveMvOptions RisingWaveToolsDialog::currentMvOptions() const {
    RisingWaveMvOptions o;
    o.schema = mvSchemaInput_ ? mvSchemaInput_->text().trimmed() : QStringLiteral("public");
    o.name = mvNameInput_ ? mvNameInput_->text().trimmed() : QString{};
    o.sourceObject = mvSourceInput_ ? mvSourceInput_->text().trimmed() : QString{};
    o.timeColumn = mvTimeColInput_ ? mvTimeColInput_->text().trimmed() : QString{};
    o.windowKind = mvWindowSelect_ ? static_cast<RisingWaveWindowKind>(mvWindowSelect_->currentData().toInt()) : RisingWaveWindowKind::Tumble;
    o.windowSize = mvWindowSizeInput_ ? mvWindowSizeInput_->text().trimmed() : QString{};
    o.slideInterval = mvSlideInput_ ? mvSlideInput_->text().trimmed() : QString{};
    o.groupByColumns = mvGroupByInput_ ? mvGroupByInput_->text().trimmed() : QString{};
    o.aggregations = mvAggInput_ ? mvAggInput_->text().trimmed() : QString{};
    return o;
}

// SQL previews
void RisingWaveToolsDialog::previewCatalogSql() {
    const auto kind = static_cast<RisingWaveCatalogKind>(catalogKindSelect_->currentData().toInt());
    previewSqlText(QStringLiteral("catalog"), risingWaveDbaBuildCatalogQuery(kind, isMaterialize_, catalogSchemaInput_->text()), trText(QStringLiteral("已生成目录查询 SQL 预览")));
}
void RisingWaveToolsDialog::previewLineageSql() {
    previewSqlText(QStringLiteral("rw_depend lineage"), risingWaveDbaBuildLineageQuery(catalogSchemaInput_->text()), trText(QStringLiteral("已生成流式血缘查询 SQL 预览")));
}
void RisingWaveToolsDialog::previewSourceSql() {
    try { previewSqlText(QStringLiteral("CREATE SOURCE"), risingWaveDbaBuildCreateSourceSql(currentSourceOptions()), trText(QStringLiteral("已生成 CREATE SOURCE SQL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void RisingWaveToolsDialog::previewSinkSql() {
    try { previewSqlText(QStringLiteral("CREATE SINK"), risingWaveDbaBuildCreateSinkSql(currentSinkOptions()), trText(QStringLiteral("已生成 CREATE SINK SQL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void RisingWaveToolsDialog::previewMvSql() {
    try { previewSqlText(QStringLiteral("CREATE MATERIALIZED VIEW"), risingWaveDbaBuildCreateMvSql(currentMvOptions()), trText(QStringLiteral("已生成 CREATE MATERIALIZED VIEW SQL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void RisingWaveToolsDialog::previewJobsSql() {
    previewSqlText(QStringLiteral("rw_ddl_progress"), risingWaveDbaBuildShowJobsSql() + QLatin1Char('\n') + risingWaveDbaBuildDdlProgressQuery(), trText(QStringLiteral("已生成作业监控 SQL 预览")));
}
void RisingWaveToolsDialog::previewCancelJobSql() {
    bool ok = false; const qint64 id = cancelJobIdInput_->text().trimmed().toLongLong(&ok);
    if (!ok) { setStatusMessage(trText(QStringLiteral("作业 ID 必须为正整数")), QStringLiteral("danger")); return; }
    try { previewSqlText(QStringLiteral("CANCEL JOBS"), risingWaveDbaBuildCancelJobsSql(id), trText(QStringLiteral("已生成 CANCEL JOBS SQL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void RisingWaveToolsDialog::previewFragmentsSql() {
    previewSqlText(QStringLiteral("rw_fragments"), risingWaveDbaBuildFragmentsQuery(fragmentFilterInput_->text()), trText(QStringLiteral("已生成 Fragment 查询 SQL 预览")));
}
void RisingWaveToolsDialog::previewParallelismSql() {
    try {
        previewSqlText(QStringLiteral("SET PARALLELISM"),
                       risingWaveDbaBuildSetParallelismSql(parKindSelect_->currentText(), parSchemaInput_->text(), parNameInput_->text(), parModeSelect_->currentText(), parFixedSpin_->value()),
                       trText(QStringLiteral("已生成并行度调整 SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void RisingWaveToolsDialog::previewWorkersSql() {
    if (isMaterialize_)
        previewSqlText(QStringLiteral("mz_clusters / mz_cluster_replicas"), materializeDbaBuildClustersQuery() + QLatin1Char('\n') + materializeDbaBuildClusterReplicasQuery(), trText(QStringLiteral("已生成 Materialize 集群查询 SQL 预览")));
    else
        previewSqlText(QStringLiteral("rw_worker_nodes"), risingWaveDbaBuildWorkerNodesQuery(), trText(QStringLiteral("已生成 Worker 节点查询 SQL 预览")));
}
void RisingWaveToolsDialog::previewInternalTablesSql() {
    previewSqlText(QStringLiteral("rw_internal_tables"), risingWaveDbaBuildInternalTablesQuery(internalFilterInput_->text()), trText(QStringLiteral("已生成内部状态表查询 SQL 预览")));
}
void RisingWaveToolsDialog::previewParametersSql() {
    previewSqlText(QStringLiteral("SHOW PARAMETERS"), risingWaveDbaBuildShowParametersSql(), trText(QStringLiteral("已生成系统参数查询 SQL 预览")));
}
void RisingWaveToolsDialog::previewAlterParamSql() {
    try { previewSqlText(QStringLiteral("ALTER SYSTEM SET"), risingWaveDbaBuildAlterSystemSetSql(paramKeyInput_->text(), paramValueInput_->text()), trText(QStringLiteral("已生成参数修改 SQL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void RisingWaveToolsDialog::previewSessionsSql() {
    previewSqlText(QStringLiteral("pg_stat_activity"), risingWaveDbaBuildSessionsQuery(sessionsActiveCheck_->isChecked(), 100), trText(QStringLiteral("已生成会话查询 SQL 预览")));
}

// Live actions
void RisingWaveToolsDialog::onRefreshCatalog() {
    const auto kind = static_cast<RisingWaveCatalogKind>(catalogKindSelect_->currentData().toInt());
    runFetchSql(trText(QStringLiteral("正在加载流式对象目录")), QStringLiteral("catalog"), risingWaveDbaBuildCatalogQuery(kind, isMaterialize_, catalogSchemaInput_->text()), 500,
                [this](const QueryResult &r) { const auto items = risingWaveDbaParseCatalogEntries(r); populateCatalogTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个流式对象")).arg(int(items.size()))); });
}
void RisingWaveToolsDialog::onLoadLineage() {
    const QString focus = lineageFocusInput_ ? lineageFocusInput_->text().trimmed() : QString{};
    runFetchSql(trText(QStringLiteral("正在解析流式血缘 DAG")), QStringLiteral("rw_depend"), risingWaveDbaBuildLineageQuery(catalogSchemaInput_->text()), 1000,
                [this, focus](const QueryResult &r) { const auto g = parseRisingWaveLineage(r, focus); populateLineageView(g); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(g.summary); });
}
void RisingWaveToolsDialog::onLoadSourceStatuses() {
    runFetchSql(trText(QStringLiteral("正在读取 Materialize Source 状态")), QStringLiteral("mz_source_statuses"), materializeDbaBuildSourceStatusesQuery(), 500,
                [this](const QueryResult &r) { const auto items = materializeDbaParseSourceStatuses(r); populateMzSourceStatusesTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条 Source 状态")).arg(int(items.size()))); });
}
void RisingWaveToolsDialog::onExecuteWizardSql(const QString &title, const QString &sql) {
    runFetchSql(trText(QStringLiteral("正在执行 %1")).arg(title), title, sql, 50,
                [this, title](const QueryResult &) { setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("%1 执行完成")).arg(title)); });
}
void RisingWaveToolsDialog::onLoadJobs() {
    runFetchSql(trText(QStringLiteral("正在查询 DDL 作业进度")), QStringLiteral("rw_ddl_progress"), risingWaveDbaBuildDdlProgressQuery(), 200,
                [this](const QueryResult &r) { const auto items = risingWaveDbaParseDdlJobs(r); populateJobsTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个运行中作业")).arg(int(items.size()))); });
}
void RisingWaveToolsDialog::onCancelJob() {
    bool ok = false; const qint64 id = cancelJobIdInput_->text().trimmed().toLongLong(&ok);
    if (!ok) { setStatusMessage(trText(QStringLiteral("作业 ID 必须为正整数")), QStringLiteral("danger")); return; }
    try {
        runFetchSql(trText(QStringLiteral("正在取消作业")), QStringLiteral("CANCEL JOBS"), risingWaveDbaBuildCancelJobsSql(id), 20,
                    [this, id](const QueryResult &) { setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已发送 CANCEL JOBS %1")).arg(id)); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void RisingWaveToolsDialog::onLoadFragments() {
    runFetchSql(trText(QStringLiteral("正在加载 Fragment 分布")), QStringLiteral("rw_fragments"), risingWaveDbaBuildFragmentsQuery(fragmentFilterInput_->text()), 500,
                [this](const QueryResult &r) { const auto items = risingWaveDbaParseFragments(r); populateFragmentsTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个 Fragment")).arg(int(items.size()))); });
}
void RisingWaveToolsDialog::onLoadActors() {
    runFetchSql(trText(QStringLiteral("正在加载 Actor 分布")), QStringLiteral("rw_actors"), risingWaveDbaBuildActorsQuery(actorFragmentIdSpin_->value(), 200), 200,
                [this](const QueryResult &r) { const auto items = risingWaveDbaParseActors(r); populateActorsTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个 Actor")).arg(int(items.size()))); });
}
void RisingWaveToolsDialog::onApplyParallelism() {
    try {
        const QString sql = risingWaveDbaBuildSetParallelismSql(parKindSelect_->currentText(), parSchemaInput_->text(), parNameInput_->text(), parModeSelect_->currentText(), parFixedSpin_->value());
        runFetchSql(trText(QStringLiteral("正在调整并行度")), QStringLiteral("SET PARALLELISM"), sql, 20,
                    [this](const QueryResult &) { setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("并行度调整指令已执行"))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void RisingWaveToolsDialog::onLoadWorkersOrClusters() {
    if (!isMaterialize_) {
        runFetchSql(trText(QStringLiteral("正在查询 Worker 节点")), QStringLiteral("rw_worker_nodes"), risingWaveDbaBuildWorkerNodesQuery(), 200,
                    [this](const QueryResult &r) { const auto items = risingWaveDbaParseWorkerNodes(r); populateWorkersTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个 Worker 节点")).arg(int(items.size()))); });
        return;
    }
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在查询 Materialize 集群与副本")), [prof](const Cancellation &cancel, QPointer<RisingWaveToolsDialog> self) {
        const QueryLimits lim{500, 4 * 1024 * 1024, 32768};
        const QueryResult cl = risingWaveDbaExecuteQuery(prof, materializeDbaBuildClustersQuery(), cancel, lim);
        const QueryResult rp = risingWaveDbaExecuteQuery(prof, materializeDbaBuildClusterReplicasQuery(), cancel, lim);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, cl, rp] {
            if (self.isNull()) return;
            if (!cl.error.isEmpty()) { self->finishWorkerWithError(cl.error); return; }
            self->populateMzClustersTable(materializeDbaParseClusters(cl));
            if (rp.error.isEmpty()) self->populateMzReplicasTable(materializeDbaParseClusterReplicas(rp));
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}
void RisingWaveToolsDialog::onLoadInternalTables() {
    runFetchSql(trText(QStringLiteral("正在加载内部状态表")), QStringLiteral("rw_internal_tables"), risingWaveDbaBuildInternalTablesQuery(internalFilterInput_->text()), 500,
                [this](const QueryResult &r) { const auto items = risingWaveDbaParseInternalTables(r); populateInternalTablesTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 张内部状态表")).arg(int(items.size()))); });
}
void RisingWaveToolsDialog::onLoadParameters() {
    runFetchSql(trText(QStringLiteral("正在读取系统参数")), QStringLiteral("SHOW PARAMETERS"), risingWaveDbaBuildShowParametersSql(), 500,
                [this](const QueryResult &r) { const auto items = risingWaveDbaParseParameters(r); populateParametersTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个系统参数")).arg(int(items.size()))); });
}
void RisingWaveToolsDialog::onApplyParameter() {
    try {
        runFetchSql(trText(QStringLiteral("正在修改系统参数")), QStringLiteral("ALTER SYSTEM SET"), risingWaveDbaBuildAlterSystemSetSql(paramKeyInput_->text(), paramValueInput_->text()), 20,
                    [this](const QueryResult &) { setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("系统参数已更新"))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void RisingWaveToolsDialog::onRunClusterAction(const QString &title, const QString &sql) {
    runFetchSql(trText(QStringLiteral("正在执行 %1")).arg(title), title, sql, 20,
                [this, title](const QueryResult &) { setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("%1 执行完成")).arg(title)); });
}
void RisingWaveToolsDialog::onLoadSessions() {
    runFetchSql(trText(QStringLiteral("正在刷新活跃会话")), QStringLiteral("pg_stat_activity"), risingWaveDbaBuildSessionsQuery(sessionsActiveCheck_->isChecked(), 100), 100,
                [this](const QueryResult &r) { const auto items = risingWaveDbaParseSessions(r); populateSessionsTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个会话")).arg(int(items.size()))); });
}

// Table populators
void RisingWaveToolsDialog::populateCatalogTable(const QVector<RisingWaveCatalogEntry> &items) {
    catalogTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(catalogTable_, r, QStringList{QString::number(e.id), e.schema, e.name, e.relationType, e.connector, e.format, e.definition.left(180)}); }
}
void RisingWaveToolsDialog::populateLineageView(const RisingWaveLineageGraph &g) {
    if (lineageSummaryLabel_) lineageSummaryLabel_->setText(g.summary);
    if (lineageTable_) {
        lineageTable_->setRowCount(int(g.edges.size()));
        for (int r = 0; r < int(g.edges.size()); ++r) {
            const auto &e = g.edges.at(r);
            setRow(lineageTable_, r, QStringList{e.upstreamSchema.isEmpty() ? e.upstreamName : e.upstreamSchema + QLatin1Char('.') + e.upstreamName, e.upstreamType,
                                                 e.downstreamSchema.isEmpty() ? e.downstreamName : e.downstreamSchema + QLatin1Char('.') + e.downstreamName, e.downstreamType});
        }
    }
    if (mermaidOutput_) mermaidOutput_->setPlainText(buildRisingWaveLineageMermaid(g, g.focusObject));
}
void RisingWaveToolsDialog::populateJobsTable(const QVector<RisingWaveDdlJobEntry> &items) {
    jobsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(jobsTable_, r, QStringList{QString::number(e.ddlId), e.progress, e.initializedAt, e.ddlStatement}); }
}
void RisingWaveToolsDialog::populateFragmentsTable(const QVector<RisingWaveFragmentEntry> &items) {
    fragmentsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(fragmentsTable_, r, QStringList{QString::number(e.fragmentId), QString::number(e.tableId), e.relationName, e.distributionType, QString::number(e.parallelism), QString::number(e.actorCount), e.stateTableIds}); }
}
void RisingWaveToolsDialog::populateActorsTable(const QVector<RisingWaveActorEntry> &items) {
    actorsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(actorsTable_, r, QStringList{QString::number(e.actorId), QString::number(e.fragmentId), QString::number(e.workerId), e.state, e.vnodeBitmap}); }
}
void RisingWaveToolsDialog::populateWorkersTable(const QVector<RisingWaveWorkerNodeEntry> &items) {
    if (!workersTable_) return;
    workersTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(workersTable_, r, QStringList{QString::number(e.id), e.host, QString::number(e.port), e.type, e.state, QString::number(e.parallelism), yn(e.isStreaming), yn(e.isServing), yn(e.isUnschedulable)}); }
}
void RisingWaveToolsDialog::populateMzClustersTable(const QVector<MaterializeClusterEntry> &items) {
    if (!mzClustersTable_) return;
    mzClustersTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(mzClustersTable_, r, QStringList{e.id, e.name, e.managed, e.owner}); }
}
void RisingWaveToolsDialog::populateMzReplicasTable(const QVector<MaterializeReplicaEntry> &items) {
    if (!mzReplicasTable_) return;
    mzReplicasTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(mzReplicasTable_, r, QStringList{e.clusterName, e.replicaName, e.size, e.state}); }
}
void RisingWaveToolsDialog::populateMzSourceStatusesTable(const QVector<MaterializeSourceStatusEntry> &items) {
    if (!mzSourceStatusTable_) return;
    mzSourceStatusTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(mzSourceStatusTable_, r, QStringList{e.sourceId, e.name, e.type, e.status, e.error}); }
}
void RisingWaveToolsDialog::populateInternalTablesTable(const QVector<RisingWaveInternalTableEntry> &items) {
    internalTablesTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(internalTablesTable_, r, QStringList{QString::number(e.id), e.schema, e.name, QString::number(e.jobId), e.jobName, e.distributionKey, e.pkIndices}); }
}
void RisingWaveToolsDialog::populateParametersTable(const QVector<RisingWaveParameterEntry> &items) {
    paramsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(paramsTable_, r, QStringList{e.name, e.value, yn(e.isMutable)}); }
}
void RisingWaveToolsDialog::populateSessionsTable(const QVector<RisingWaveSessionEntry> &items) {
    sessionsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) { const auto &e = items.at(r); setRow(sessionsTable_, r, QStringList{QString::number(e.pid), e.user, e.database, e.clientAddr, e.state, e.waitEvent, e.query}); }
}

} // namespace quesail::ui
