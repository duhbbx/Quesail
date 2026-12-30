// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "doris_tools_dialog.hpp"
#include "doris_governance_page.hpp"
#include "doris_ingest_page.hpp"
#include "doris_layout_page.hpp"
#include "doris_mv_page.hpp"
#include "doris_page_host.hpp"
#include "doris_profile_page.hpp"
#include "doris_storage_page.hpp"
#include "doris_stream_load_page.hpp"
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

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

constexpr Qt::Alignment kAlignL = Qt::AlignLeft | Qt::AlignVCenter;
constexpr Qt::Alignment kAlignR = Qt::AlignRight | Qt::AlignVCenter;
constexpr Qt::Alignment kAlignC = Qt::AlignCenter;

QTableWidgetItem *makeTextItem(const QString &text, Qt::Alignment align = kAlignL) {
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

template <typename Fn>
PushButton *makeBtn(const QString &text, QWidget *parent, Fn &&slot, bool primary = false, const QString &objName = {}) {
    auto *btn = new PushButton(text, parent);
    if (!objName.isEmpty())
        btn->setObjectName(objName);
    if (primary)
        btn->setProperty("primary", true);
    QObject::connect(btn, &PushButton::clicked, parent, std::forward<Fn>(slot));
    return btn;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        table->setItem(row, c, makeTextItem(values.at(c), (c < int(aligns.size())) ? aligns.at(c) : kAlignL));
    }
}

QString numText(qint64 value) { return QString::number(value); }
QString fixedText(double value, int prec = 2) { return QString::number(value, 'f', prec); }
QString boolLabel(bool value) { return value ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("default") : profile.database.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("root") : profile.user.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2@%3:%4  ·  %5").arg(name, user, host).arg(profile.port).arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows).arg(int(res.rows.size())).arg(res.elapsedMs);
}

QStringList splitPartitions(const QString &raw) {
    QStringList out;
    const QStringList parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString p = parts.at(i).trimmed();
        if (!p.isEmpty())
            out.append(p);
    }
    return out;
}

bool parsePositiveId(const QString &text, qint64 *valueOut) {
    bool ok = false;
    const qint64 id = text.trimmed().toLongLong(&ok);
    if (!ok || id <= 0)
        return false;
    if (valueOut)
        *valueOut = id;
    return true;
}

} // namespace

DorisToolsDialog::DorisToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile), starRocksMode_(isStarRocksDatabase(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("dorisToolsDialog"));
    setWindowTitle(trText(QStringLiteral("%1 DBA 工具箱")).arg(dorisEngineDisplayName(profile_.driver)));
    resize(1020, 700);
    setMinimumSize(860, 580);
    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

DorisToolsDialog::~DorisToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

bool DorisToolsDialog::isStarRocksMode() const { return starRocksMode_; }

QString DorisToolsDialog::engineBadgeText() const {
    return engineBadge_ ? engineBadge_->text() : dorisEngineDisplayName(profile_.driver);
}

void DorisToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("dorisSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("集群节点与磁盘")),
        trText(QStringLiteral("导入作业监控")),
        trText(QStringLiteral("副本与分桶健康")),
        trText(QStringLiteral("Compaction 与查询查杀")),
        trText(QStringLiteral("Stream Load 导入")),
        trText(QStringLiteral("分区与物理布局")),
        trText(QStringLiteral("异步物化视图")),
        trText(QStringLiteral("冷热分层与存算")),
        trText(QStringLiteral("Profile 与执行诊断")),
        trText(QStringLiteral("Kafka / S3 导入迁移")),
        trText(QStringLiteral("负载隔离与安全审计"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("dorisPages"));
    auto wrapTab = [&](QWidget *mainPage, const QString &mainLabel, QWidget *extra, const QString &extraLabel) {
        auto *tabs = new QTabWidget(pages_);
        tabs->addTab(mainPage, mainLabel);
        tabs->addTab(extra, extraLabel);
        return tabs;
    };
    jobMonitor_ = new OlapLoadJobMonitorWidget(profile_.driver, pages_);
    skewWidget_ = new OlapPartitionSkewWidget(profile_.driver, pages_);
    connect(jobMonitor_, &OlapLoadJobMonitorWidget::refreshRequested, this, [this] { onLoadJobs(); });
    connect(skewWidget_, &OlapPartitionSkewWidget::copySqlRequested, this, [this](const QString &sql) {
        previewSqlText(trText(QStringLiteral("分区健康诊断 SQL")), sql, trText(QStringLiteral("已生成并复制诊断 SQL")));
    });
    pages_->addWidget(buildClusterNodesPage());
    pages_->addWidget(wrapTab(buildLoadJobsPage(), trText(QStringLiteral("导入作业")), jobMonitor_, trText(QStringLiteral("实时作业监控"))));
    pages_->addWidget(wrapTab(buildReplicaHealthPage(), trText(QStringLiteral("副本与分桶")), skewWidget_, trText(QStringLiteral("倾斜与健康分析"))));
    pages_->addWidget(buildCompactionAndKillPage());
    pages_->addWidget(buildStreamLoadPage());
    DorisPageHost pageHost{
        profile_,
        starRocksMode_,
        [this](const QString &comment, const QString &sql, const QString &msg) { previewSqlText(comment, sql, msg); },
        [this](const QString &label, const QString &sql, const QString &okBadge) { runSqlAction(label, sql, okBadge); },
        [this](const QString &label, const QString &comment, const QString &sql, int maxRows, std::function<void(const QueryResult &)> cb) {
            runFetchSql(label, comment, sql, maxRows, std::move(cb));
        },
        [this](const QString &text) { appendConsole(text); },
        [this](const QString &text, const QString &tone) { setStatusMessage(text, tone); },
        [this](const QString &text, const QString &kind) { setHeaderBadge(text, kind); }
    };
    layoutPage_ = new DorisLayoutPage(pageHost, pages_);
    mvPage_ = new DorisMvPage(pageHost, pages_);
    storagePage_ = new DorisStoragePage(pageHost, pages_);
    profilePage_ = new DorisProfilePage(pageHost, pages_);
    ingestPage_ = new DorisIngestPage(pageHost, pages_);
    governancePage_ = new DorisGovernancePage(pageHost, pages_);
    pages_->addWidget(wrapInScrollPage(layoutPage_));
    pages_->addWidget(mvPage_);
    pages_->addWidget(wrapInScrollPage(storagePage_));
    pages_->addWidget(profilePage_);
    pages_->addWidget(wrapInScrollPage(ingestPage_));
    pages_->addWidget(wrapInScrollPage(governancePage_));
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

QFrame *DorisToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *DorisToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *DorisToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *DorisToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(
        trText(QStringLiteral("%1 DBA 工具箱")).arg(dorisEngineDisplayName(profile_.driver)), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(dorisEngineDisplayName(profile_.driver), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("dorisEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("dorisStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = makeBtn(trText(QStringLiteral("刷新状态")), card, [this] { onRefreshStatus(); }, false,
                                QStringLiteral("dorisRefreshStatusBtn"));
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *DorisToolsDialog::buildClusterNodesPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto addNodeCard = [&](const QString &title, const QString &previewObj, const QString &refreshText,
                           bool primary, auto &&onPreview, auto &&onRefresh, PushButton *&btnOut, QFrame **cardOut = nullptr) {
        QFrame *card = makeCard(container);
        if (cardOut)
            *cardOut = card;
        QVBoxLayout *layout = makeCardLayout(card);
        auto *hdr = new QHBoxLayout();
        hdr->addWidget(makeSectionTitle(title, card));
        hdr->addStretch(1);
        hdr->addWidget(makeBtn(trText(QStringLiteral("预览 SQL")), card, std::forward<decltype(onPreview)>(onPreview), false, previewObj));
        btnOut = makeBtn(refreshText, card, std::forward<decltype(onRefresh)>(onRefresh), primary);
        hdr->addWidget(btnOut);
        layout->addLayout(hdr);
        pageLayout->addWidget(card);
        return std::pair<QFrame *, QVBoxLayout *>{card, layout};
    };

    auto fe = addNodeCard(trText(QStringLiteral("FE 前端节点 (SHOW FRONTENDS)")), QStringLiteral("dorisPreviewFeBtn"),
                          trText(QStringLiteral("刷新 FE")), true, [this] { previewFrontendsSql(); },
                          [this] { onRefreshFrontends(); }, feRefreshBtn_);
    frontendTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("节点名")), trText(QStringLiteral("主机")), QStringLiteral("Query"),
                    QStringLiteral("HTTP"), QStringLiteral("RPC"), trText(QStringLiteral("角色")), QStringLiteral("Master"),
                    trText(QStringLiteral("存活")), trText(QStringLiteral("版本")), trText(QStringLiteral("最后心跳")),
                    trText(QStringLiteral("错误"))},
        QVector<int>{130, 130, 62, 62, 62, 76, 62, 54, 110, 136, 120}, QStringLiteral("dorisFrontendTable"), fe.first);
    frontendTable_->setMinimumHeight(130);
    fe.second->addWidget(frontendTable_);

    auto be = addNodeCard(trText(QStringLiteral("BE 存储节点与磁盘 (SHOW BACKENDS)")), QStringLiteral("dorisPreviewBeBtn"),
                          trText(QStringLiteral("刷新 BE")), true, [this] { previewBackendsSql(); },
                          [this] { onRefreshBackends(); }, beRefreshBtn_);
    backendTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("主机")), trText(QStringLiteral("存活")),
                    trText(QStringLiteral("下线中")), trText(QStringLiteral("Tablet 数")), trText(QStringLiteral("已用")),
                    trText(QStringLiteral("可用")), trText(QStringLiteral("总容量")), trText(QStringLiteral("使用率")),
                    trText(QStringLiteral("最大盘")), trText(QStringLiteral("标签")), trText(QStringLiteral("版本"))},
        QVector<int>{68, 130, 52, 60, 74, 86, 86, 86, 70, 70, 110, 100}, QStringLiteral("dorisBackendTable"), be.first);
    backendTable_->setMinimumHeight(140);
    be.second->addWidget(backendTable_);

    auto cn = addNodeCard(trText(QStringLiteral("Compute Nodes 计算节点 (SHOW COMPUTE NODES)")), QStringLiteral("dorisPreviewCnBtn"),
                          trText(QStringLiteral("刷新 CN")), false, [this] { previewComputeNodesSql(); },
                          [this] { onRefreshComputeNodes(); }, cnRefreshBtn_, &computeCard_);
    computeCard_->setObjectName(QStringLiteral("dorisComputeCard"));
    computeTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("主机")), trText(QStringLiteral("存活")),
                    QStringLiteral("BE"), QStringLiteral("HTTP"), trText(QStringLiteral("版本")),
                    trText(QStringLiteral("标签")), trText(QStringLiteral("最后心跳")), trText(QStringLiteral("错误"))},
        QVector<int>{72, 140, 56, 64, 64, 110, 110, 140, 120}, QStringLiteral("dorisComputeTable"), cn.first);
    computeTable_->setMinimumHeight(110);
    cn.second->addWidget(computeTable_);
    computeCard_->setVisible(starRocksMode_);

    auto br = addNodeCard(trText(QStringLiteral("Broker 节点 (SHOW BROKER)")), {},
                          trText(QStringLiteral("刷新 Broker")), false,
                          [this] { previewSqlText(QStringLiteral("Broker"), buildDorisShowBrokerSql(), trText(QStringLiteral("已生成 Broker 查询 SQL 预览"))); },
                          [this] { onRefreshBrokers(); }, brokerRefreshBtn_);
    brokerTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("主机")), trText(QStringLiteral("端口")),
                    trText(QStringLiteral("存活")), trText(QStringLiteral("最后心跳")), trText(QStringLiteral("错误"))},
        QVector<int>{130, 140, 68, 56, 146, 160}, QStringLiteral("dorisBrokerTable"), br.first);
    brokerTable_->setMinimumHeight(110);
    br.second->addWidget(brokerTable_);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DorisToolsDialog::buildLoadJobsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *loadCard = makeCard(container);
    auto *lLayout = makeCardLayout(loadCard, trText(QStringLiteral("批量导入作业 (SHOW LOAD)")));
    auto *lFilter = new QHBoxLayout();
    lFilter->setSpacing(8);
    loadDbInput_ = new TextInput(loadCard);
    loadDbInput_->setText(profile_.database);
    loadDbInput_->setPlaceholderText(trText(QStringLiteral("数据库")));
    loadStateSelect_ = new Select(loadCard);
    loadStateSelect_->addItem(trText(QStringLiteral("全部")), QStringLiteral("ALL"));
    const QStringList states = QStringList{QStringLiteral("PENDING"), QStringLiteral("ETL"), QStringLiteral("LOADING"),
                                           QStringLiteral("FINISHED"), QStringLiteral("CANCELLED")};
    for (int i = 0; i < int(states.size()); ++i)
        loadStateSelect_->addItem(states.at(i), states.at(i));
    loadLabelFilterInput_ = new TextInput(loadCard);
    loadLabelFilterInput_->setPlaceholderText(trText(QStringLiteral("Label 关键字")));
    loadLimitSpin_ = new NumberInput(loadCard);
    loadLimitSpin_->setRange(1, 500);
    loadLimitSpin_->setValue(100);
    loadRefreshBtn_ = makeBtn(trText(QStringLiteral("刷新导入")), loadCard, [this] { onLoadJobs(); }, true);
    lFilter->addWidget(loadDbInput_, 1);
    lFilter->addWidget(loadStateSelect_);
    lFilter->addWidget(loadLabelFilterInput_, 1);
    lFilter->addWidget(loadLimitSpin_);
    lFilter->addWidget(makeBtn(trText(QStringLiteral("预览 SQL")), loadCard, [this] { onPreviewLoadSql(); }));
    lFilter->addWidget(loadRefreshBtn_);
    lLayout->addLayout(lFilter);

    loadTable_ = makeStyledTable(
        QStringList{QStringLiteral("Job ID"), QStringLiteral("Label"), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("进度")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("创建时间")), trText(QStringLiteral("完成时间")),
                    trText(QStringLiteral("错误信息"))},
        QVector<int>{86, 170, 86, 86, 90, 136, 136, 160}, QStringLiteral("dorisLoadTable"), loadCard);
    loadTable_->setMinimumHeight(140);
    connect(loadTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = loadTable_->currentRow();
        if (row >= 0 && row < int(loadEntries_.size()))
            setLoadCancelValues(loadDbInput_->text().trimmed(), loadEntries_.at(row).label);
    });
    lLayout->addWidget(loadTable_);

    auto *cancelRow = new QHBoxLayout();
    cancelRow->setSpacing(8);
    cancelLoadDbInput_ = new TextInput(loadCard);
    cancelLoadDbInput_->setObjectName(QStringLiteral("dorisCancelLoadDbInput"));
    cancelLoadDbInput_->setText(profile_.database);
    cancelLoadDbInput_->setPlaceholderText(trText(QStringLiteral("库名(可选)")));
    cancelLoadLabelInput_ = new TextInput(loadCard);
    cancelLoadLabelInput_->setObjectName(QStringLiteral("dorisCancelLoadLabelInput"));
    cancelLoadLabelInput_->setPlaceholderText(trText(QStringLiteral("输入待取消导入任务的 Label")));
    cancelLoadBtn_ = makeBtn(trText(QStringLiteral("取消导入")), loadCard, [this] { onCancelLoad(); });
    cancelRow->addWidget(new QLabel(QStringLiteral("DB"), loadCard));
    cancelRow->addWidget(cancelLoadDbInput_);
    cancelRow->addWidget(new QLabel(QStringLiteral("Label"), loadCard));
    cancelRow->addWidget(cancelLoadLabelInput_, 1);
    cancelRow->addWidget(makeBtn(trText(QStringLiteral("预览取消 SQL")), loadCard, [this] { previewCancelLoadSql(); },
                                 false, QStringLiteral("dorisPreviewCancelLoadBtn")));
    cancelRow->addWidget(cancelLoadBtn_);
    lLayout->addLayout(cancelRow);
    pageLayout->addWidget(loadCard);

    auto *rlCard = makeCard(container);
    auto *rLayout = makeCardLayout(rlCard, trText(QStringLiteral("例行导入作业 (SHOW ROUTINE LOAD)")));
    auto *rFilter = new QHBoxLayout();
    rFilter->setSpacing(8);
    rlDbInput_ = new TextInput(rlCard);
    rlDbInput_->setText(profile_.database);
    rlDbInput_->setPlaceholderText(trText(QStringLiteral("数据库")));
    rlJobInput_ = new TextInput(rlCard);
    rlJobInput_->setPlaceholderText(trText(QStringLiteral("作业名(可选)")));
    rlIncludeAllCheck_ = new CheckBox(trText(QStringLiteral("包含历史")), rlCard);
    rlRefreshBtn_ = makeBtn(trText(QStringLiteral("刷新作业")), rlCard, [this] { onLoadRoutineJobs(); }, true);
    rFilter->addWidget(rlDbInput_, 1);
    rFilter->addWidget(rlJobInput_, 1);
    rFilter->addWidget(rlIncludeAllCheck_);
    rFilter->addWidget(makeBtn(trText(QStringLiteral("预览 SQL")), rlCard, [this] { onPreviewRoutineLoadSql(); }));
    rFilter->addWidget(rlRefreshBtn_);
    rLayout->addLayout(rFilter);

    rlTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("作业名")), trText(QStringLiteral("数据库")),
                    trText(QStringLiteral("表名")), trText(QStringLiteral("状态")), trText(QStringLiteral("数据源")),
                    trText(QStringLiteral("任务数")), trText(QStringLiteral("进度")), trText(QStringLiteral("状态变更原因"))},
        QVector<int>{78, 130, 100, 110, 84, 78, 62, 130, 160}, QStringLiteral("dorisRoutineLoadTable"), rlCard);
    rlTable_->setMinimumHeight(140);
    connect(rlTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = rlTable_->currentRow();
        if (row >= 0 && row < int(routineEntries_.size()))
            setRoutineLoadFormValues(routineEntries_.at(row).dbName, routineEntries_.at(row).name);
    });
    rLayout->addWidget(rlTable_);

    auto *rlActionRow = new QHBoxLayout();
    rlActionRow->setSpacing(8);
    rlActionDbInput_ = new TextInput(rlCard);
    rlActionDbInput_->setObjectName(QStringLiteral("dorisRoutineDbInput"));
    rlActionDbInput_->setText(profile_.database);
    rlActionDbInput_->setPlaceholderText(trText(QStringLiteral("库名")));
    rlActionJobInput_ = new TextInput(rlCard);
    rlActionJobInput_->setObjectName(QStringLiteral("dorisRoutineJobInput"));
    rlActionJobInput_->setPlaceholderText(trText(QStringLiteral("Routine Load 作业名")));
    rlPauseBtn_ = makeBtn(trText(QStringLiteral("暂停")), rlCard, [this] { onExecuteRoutineLoadAction(DorisRoutineLoadAction::Pause); });
    rlResumeBtn_ = makeBtn(trText(QStringLiteral("恢复")), rlCard, [this] { onExecuteRoutineLoadAction(DorisRoutineLoadAction::Resume); });
    rlStopBtn_ = makeBtn(trText(QStringLiteral("停止")), rlCard, [this] { onExecuteRoutineLoadAction(DorisRoutineLoadAction::Stop); });
    rlActionRow->addWidget(rlActionDbInput_, 1);
    rlActionRow->addWidget(rlActionJobInput_, 1);
    rlActionRow->addWidget(makeBtn(trText(QStringLiteral("预览暂停 SQL")), rlCard,
                                   [this] { previewRoutineLoadActionSql(DorisRoutineLoadAction::Pause); },
                                   false, QStringLiteral("dorisPreviewPauseRlBtn")));
    rlActionRow->addWidget(rlPauseBtn_);
    rlActionRow->addWidget(rlResumeBtn_);
    rlActionRow->addWidget(rlStopBtn_);
    rLayout->addLayout(rlActionRow);
    pageLayout->addWidget(rlCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DorisToolsDialog::buildReplicaHealthPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *repCard = makeCard(container);
    auto *repLayout = makeCardLayout(repCard, trText(QStringLiteral("副本健康检查 (ADMIN SHOW REPLICA STATUS)")));
    auto *repFilter = new QHBoxLayout();
    repFilter->setSpacing(8);
    replicaDbInput_ = new TextInput(repCard);
    replicaDbInput_->setText(profile_.database);
    replicaDbInput_->setPlaceholderText(trText(QStringLiteral("数据库")));
    replicaTableInput_ = new TextInput(repCard);
    replicaTableInput_->setPlaceholderText(trText(QStringLiteral("表名")));
    replicaPartitionInput_ = new TextInput(repCard);
    replicaPartitionInput_->setPlaceholderText(trText(QStringLiteral("分区(可选)")));
    replicaUnhealthyCheck_ = new CheckBox(trText(QStringLiteral("仅异常副本")), repCard);
    replicaUnhealthyCheck_->setChecked(true);
    replicaLoadBtn_ = makeBtn(trText(QStringLiteral("检查副本")), repCard, [this] { onLoadReplicaStatus(); }, true);
    repFilter->addWidget(replicaDbInput_, 1);
    repFilter->addWidget(replicaTableInput_, 1);
    repFilter->addWidget(replicaPartitionInput_, 1);
    repFilter->addWidget(replicaUnhealthyCheck_);
    repFilter->addWidget(makeBtn(trText(QStringLiteral("预览 SQL")), repCard, [this] { onPreviewReplicaStatusSql(); }));
    repFilter->addWidget(replicaLoadBtn_);
    repLayout->addLayout(repFilter);

    replicaTable_ = makeStyledTable(
        QStringList{QStringLiteral("Tablet ID"), QStringLiteral("Replica ID"), QStringLiteral("Backend ID"),
                    trText(QStringLiteral("版本")), trText(QStringLiteral("失败版本")), trText(QStringLiteral("版本数")),
                    trText(QStringLiteral("数据字节")), trText(QStringLiteral("行数")), trText(QStringLiteral("状态")),
                    QStringLiteral("IsBad"), trText(QStringLiteral("健康状态"))},
        QVector<int>{88, 88, 80, 68, 72, 62, 86, 76, 80, 56, 110}, QStringLiteral("dorisReplicaTable"), repCard);
    replicaTable_->setMinimumHeight(140);
    connect(replicaTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = replicaTable_->currentRow();
        if (row >= 0 && row < int(replicaEntries_.size())) {
            const auto &e = replicaEntries_.at(row);
            setReplicaStatusFormValues(e.tabletId, e.backendId, e.isBad ? QStringLiteral("ok") : QStringLiteral("bad"));
        }
    });
    repLayout->addWidget(replicaTable_);
    pageLayout->addWidget(repCard);

    auto *dataCard = makeCard(container);
    auto *dLayout = makeCardLayout(dataCard, trText(QStringLiteral("数据大小与分布 (SHOW DATA)")));
    auto *dFilter = new QHBoxLayout();
    dFilter->setSpacing(8);
    dataDbInput_ = new TextInput(dataCard);
    dataDbInput_->setText(profile_.database);
    dataDbInput_->setPlaceholderText(trText(QStringLiteral("数据库(可选)")));
    dataTableInput_ = new TextInput(dataCard);
    dataTableInput_->setPlaceholderText(trText(QStringLiteral("表名(可选)")));
    dataLoadBtn_ = makeBtn(trText(QStringLiteral("查询容量")), dataCard, [this] { onLoadDataSizes(); });
    dFilter->addWidget(dataDbInput_, 1);
    dFilter->addWidget(dataTableInput_, 1);
    dFilter->addWidget(makeBtn(trText(QStringLiteral("预览 SQL")), dataCard, [this] { onPreviewShowDataSql(); }));
    dFilter->addWidget(dataLoadBtn_);
    dLayout->addLayout(dFilter);

    dataTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("表名")), trText(QStringLiteral("索引名")), trText(QStringLiteral("大小")),
                    trText(QStringLiteral("副本数")), trText(QStringLiteral("远端大小")), trText(QStringLiteral("行数"))},
        QVector<int>{160, 140, 110, 80, 110, 100}, QStringLiteral("dorisDataSizeTable"), dataCard);
    dataTable_->setMinimumHeight(120);
    dLayout->addWidget(dataTable_);
    dataSummaryLabel_ = new QLabel(dataCard);
    dataSummaryLabel_->setProperty("i18nSkip", true);
    dataSummaryLabel_->setProperty("muted", true);
    dLayout->addWidget(dataSummaryLabel_);
    pageLayout->addWidget(dataCard);

    auto *repairCard = makeCard(container);
    auto *fixLayout = makeCardLayout(repairCard, trText(QStringLiteral("副本修复与状态标记")));
    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    repairDbInput_ = new TextInput(repairCard);
    repairDbInput_->setObjectName(QStringLiteral("dorisRepairDbInput"));
    repairDbInput_->setText(profile_.database);
    repairTableInput_ = new TextInput(repairCard);
    repairTableInput_->setObjectName(QStringLiteral("dorisRepairTableInput"));
    repairTableInput_->setPlaceholderText(trText(QStringLiteral("表名")));
    repairPartitionsInput_ = new TextInput(repairCard);
    repairPartitionsInput_->setObjectName(QStringLiteral("dorisRepairPartitionsInput"));
    repairPartitionsInput_->setPlaceholderText(trText(QStringLiteral("可选，多个分区用逗号分隔")));
    auto *repairRow = new QHBoxLayout();
    repairRow->setSpacing(8);
    repairRow->addWidget(repairDbInput_, 1);
    repairRow->addWidget(repairTableInput_, 1);
    repairRow->addWidget(repairPartitionsInput_, 1);
    repairRow->addWidget(makeBtn(trText(QStringLiteral("预览修复 SQL")), repairCard, [this] { previewRepairTableSql(); },
                                 false, QStringLiteral("dorisPreviewRepairBtn")));
    repairExecBtn_ = makeBtn(trText(QStringLiteral("执行修复")), repairCard, [this] { onExecuteRepairTable(); });
    repairRow->addWidget(repairExecBtn_);
    form->addRow(QStringLiteral("REPAIR TABLE"), repairRow);

    setReplicaTabletInput_ = new TextInput(repairCard);
    setReplicaTabletInput_->setObjectName(QStringLiteral("dorisReplicaTabletIdInput"));
    setReplicaTabletInput_->setPlaceholderText(QStringLiteral("Tablet ID"));
    setReplicaBackendInput_ = new TextInput(repairCard);
    setReplicaBackendInput_->setObjectName(QStringLiteral("dorisReplicaBackendIdInput"));
    setReplicaBackendInput_->setPlaceholderText(QStringLiteral("Backend ID"));
    setReplicaStatusSelect_ = new Select(repairCard);
    setReplicaStatusSelect_->setObjectName(QStringLiteral("dorisReplicaStatusSelect"));
    setReplicaStatusSelect_->addItem(QStringLiteral("bad"), QStringLiteral("bad"));
    setReplicaStatusSelect_->addItem(QStringLiteral("ok"), QStringLiteral("ok"));
    setReplicaStatusSelect_->addItem(QStringLiteral("drop"), QStringLiteral("drop"));
    auto *setRow = new QHBoxLayout();
    setRow->setSpacing(8);
    setRow->addWidget(setReplicaTabletInput_, 1);
    setRow->addWidget(setReplicaBackendInput_, 1);
    setRow->addWidget(setReplicaStatusSelect_);
    setRow->addWidget(makeBtn(trText(QStringLiteral("预览状态 SQL")), repairCard, [this] { previewSetReplicaStatusSql(); },
                              false, QStringLiteral("dorisPreviewSetReplicaBtn")));
    setReplicaExecBtn_ = makeBtn(trText(QStringLiteral("应用状态")), repairCard, [this] { onExecuteSetReplicaStatus(); });
    setRow->addWidget(setReplicaExecBtn_);
    form->addRow(QStringLiteral("SET REPLICA"), setRow);

    fixLayout->addLayout(form);
    pageLayout->addWidget(repairCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DorisToolsDialog::buildCompactionAndKillPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *compCard = makeCard(container);
    auto *cLayout = makeCardLayout(compCard, trText(QStringLiteral("Compaction 与 Tablet 概览")));
    auto *cControls = new QHBoxLayout();
    cControls->setSpacing(8);
    tabletDbInput_ = new TextInput(compCard);
    tabletDbInput_->setText(profile_.database);
    tabletDbInput_->setPlaceholderText(trText(QStringLiteral("数据库")));
    tabletTableInput_ = new TextInput(compCard);
    tabletTableInput_->setPlaceholderText(trText(QStringLiteral("表名")));
    tabletLimitSpin_ = new NumberInput(compCard);
    tabletLimitSpin_->setRange(1, 500);
    tabletLimitSpin_->setValue(100);
    compactionProcBtn_ = makeBtn(trText(QStringLiteral("查询 Compaction")), compCard, [this] { onLoadCompactionsProc(); });
    tabletsLoadBtn_ = makeBtn(trText(QStringLiteral("查询 Tablets")), compCard, [this] { onLoadTablets(); }, true);
    cControls->addWidget(tabletDbInput_, 1);
    cControls->addWidget(tabletTableInput_, 1);
    cControls->addWidget(tabletLimitSpin_);
    cControls->addWidget(makeBtn(trText(QStringLiteral("预览 Compaction")), compCard, [this] { onPreviewCompactionsProcSql(); }));
    cControls->addWidget(compactionProcBtn_);
    cControls->addWidget(makeBtn(trText(QStringLiteral("预览 Tablets")), compCard, [this] { onPreviewTabletsSql(); }));
    cControls->addWidget(tabletsLoadBtn_);
    cLayout->addLayout(cControls);

    compactionTable_ = makeStyledTable(
        QStringList{QStringLiteral("Tablet ID"), QStringLiteral("Backend ID"), trText(QStringLiteral("版本数")),
                    trText(QStringLiteral("数据大小")), trText(QStringLiteral("行数")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("Compaction 状态 / URL"))},
        QVector<int>{88, 80, 68, 92, 80, 86, 260}, QStringLiteral("dorisCompactionTable"), compCard);
    compactionTable_->setMinimumHeight(130);
    cLayout->addWidget(compactionTable_);
    pageLayout->addWidget(compCard);

    auto *procCard = makeCard(container);
    auto *pLayout = makeCardLayout(procCard);
    auto *pHeader = new QHBoxLayout();
    pHeader->addWidget(makeSectionTitle(trText(QStringLiteral("活跃查询与查杀 (SHOW FULL PROCESSLIST)")), procCard));
    pHeader->addStretch(1);
    pHeader->addWidget(makeBtn(trText(QStringLiteral("预览 SQL")), procCard, [this] {
        previewSqlText(QStringLiteral("Processlist"), buildDorisShowProcesslistSql(),
                       trText(QStringLiteral("已生成会话列表 SQL 预览")));
    }));
    procLoadBtn_ = makeBtn(trText(QStringLiteral("刷新会话")), procCard, [this] { onLoadProcesslist(); }, true);
    pHeader->addWidget(procLoadBtn_);
    pLayout->addLayout(pHeader);

    processTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("用户")), trText(QStringLiteral("主机")),
                    QStringLiteral("DB"), trText(QStringLiteral("命令")), trText(QStringLiteral("耗时(s)")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("SQL 语句"))},
        QVector<int>{78, 84, 130, 90, 76, 68, 96, 260}, QStringLiteral("dorisProcessTable"), procCard);
    processTable_->setMinimumHeight(140);
    connect(processTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = processTable_->currentRow();
        if (row >= 0 && row < int(processEntries_.size()))
            setKillConnectionId(processEntries_.at(row).id, killQueryOnlyCheck_->isChecked());
    });
    pLayout->addWidget(processTable_);

    auto *killRow = new QHBoxLayout();
    killRow->setSpacing(8);
    killIdInput_ = new TextInput(procCard);
    killIdInput_->setObjectName(QStringLiteral("dorisKillIdInput"));
    killIdInput_->setPlaceholderText(trText(QStringLiteral("输入正整数会话 ID")));
    killQueryOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅终止查询 (KILL QUERY)")), procCard);
    killExecBtn_ = makeBtn(trText(QStringLiteral("执行查杀")), procCard, [this] { onExecuteKill(); });
    killRow->addWidget(new QLabel(QStringLiteral("ID"), procCard));
    killRow->addWidget(killIdInput_, 1);
    killRow->addWidget(killQueryOnlyCheck_);
    killRow->addWidget(makeBtn(trText(QStringLiteral("预览查杀 SQL")), procCard, [this] { previewKillSql(); },
                               false, QStringLiteral("dorisPreviewKillBtn")));
    killRow->addWidget(killExecBtn_);
    pLayout->addLayout(killRow);
    pageLayout->addWidget(procCard);

    auto *rgCard = makeCard(container);
    auto *rgLayout = makeCardLayout(rgCard);
    auto *rgHeader = new QHBoxLayout();
    rgHeader->addWidget(makeSectionTitle(trText(QStringLiteral("资源组概览 (SHOW RESOURCE GROUPS)")), rgCard));
    rgHeader->addStretch(1);
    rgAllCheck_ = new CheckBox(QStringLiteral("ALL"), rgCard);
    rgAllCheck_->setChecked(starRocksMode_);
    rgHeader->addWidget(rgAllCheck_);
    rgHeader->addWidget(makeBtn(trText(QStringLiteral("预览 SQL")), rgCard, [this] { onPreviewResourceGroupsSql(); }));
    rgLoadBtn_ = makeBtn(trText(QStringLiteral("刷新资源组")), rgCard, [this] { onLoadResourceGroups(); });
    rgHeader->addWidget(rgLoadBtn_);
    rgLayout->addLayout(rgHeader);

    rgTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), QStringLiteral("ID"), trText(QStringLiteral("CPU 权重/核")),
                    trText(QStringLiteral("内存限制")), trText(QStringLiteral("并发限制")),
                    trText(QStringLiteral("大查询限制")), trText(QStringLiteral("分类器 / 属性"))},
        QVector<int>{130, 68, 96, 92, 82, 98, 220}, QStringLiteral("dorisResourceGroupTable"), rgCard);
    rgTable_->setMinimumHeight(110);
    rgLayout->addWidget(rgTable_);
    pageLayout->addWidget(rgCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DorisToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与 SQL 预览")), card);
    applyRelativeFont(title, 0, true);
    header->addWidget(title);
    header->addStretch(1);
    header->addWidget(makeBtn(trText(QStringLiteral("复制")), card, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    }));
    header->addWidget(makeBtn(trText(QStringLiteral("清空")), card, [this] { consoleOutput_->clear(); }));
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("dorisConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *DorisToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("dorisStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);
    cancelBtn_ = makeBtn(trText(QStringLiteral("取消任务")), bar, [this] { cancelActiveTask(); });
    cancelBtn_->setEnabled(false);
    layout->addWidget(cancelBtn_);
    closeBtn_ = makeBtn(trText(QStringLiteral("关闭")), bar, [this] { close(); });
    layout->addWidget(closeBtn_);
    return bar;
}

void DorisToolsDialog::refreshThemeStyles() {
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
    if (layoutPage_) layoutPage_->refreshThemeStyles();
    if (mvPage_) mvPage_->refreshThemeStyles();
    if (storagePage_) storagePage_->refreshThemeStyles();
    if (profilePage_) profilePage_->refreshThemeStyles();
    if (ingestPage_) ingestPage_->refreshThemeStyles();
    if (governancePage_) governancePage_->refreshThemeStyles();
}

void DorisToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int DorisToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString DorisToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void DorisToolsDialog::setLoadCancelValues(const QString &dbName, const QString &label) {
    if (cancelLoadDbInput_)
        cancelLoadDbInput_->setText(dbName);
    if (cancelLoadLabelInput_)
        cancelLoadLabelInput_->setText(label);
}

void DorisToolsDialog::setRoutineLoadFormValues(const QString &dbName, const QString &jobName) {
    if (rlActionDbInput_)
        rlActionDbInput_->setText(dbName);
    if (rlActionJobInput_)
        rlActionJobInput_->setText(jobName);
}

void DorisToolsDialog::setReplicaRepairFormValues(const QString &dbName, const QString &tableName, const QString &partitions) {
    if (repairDbInput_)
        repairDbInput_->setText(dbName);
    if (repairTableInput_)
        repairTableInput_->setText(tableName);
    if (repairPartitionsInput_)
        repairPartitionsInput_->setText(partitions);
}

void DorisToolsDialog::setReplicaStatusFormValues(qint64 tabletId, qint64 backendId, const QString &status) {
    if (setReplicaTabletInput_)
        setReplicaTabletInput_->setText(QString::number(tabletId));
    if (setReplicaBackendInput_)
        setReplicaBackendInput_->setText(QString::number(backendId));
    if (setReplicaStatusSelect_) {
        const int idx = setReplicaStatusSelect_->findData(status.trimmed().toLower());
        if (idx >= 0)
            setReplicaStatusSelect_->setCurrentIndex(idx);
    }
}

void DorisToolsDialog::setKillConnectionId(qint64 connectionId, bool queryOnly) {
    if (killIdInput_)
        killIdInput_->setText(QString::number(connectionId));
    if (killQueryOnlyCheck_)
        killQueryOnlyCheck_->setChecked(queryOnly);
}

void DorisToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void DorisToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void DorisToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void DorisToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    if (streamLoadPage_)
        streamLoadPage_->setBusy(busy);
    if (layoutPage_) layoutPage_->setBusy(busy);
    if (mvPage_) mvPage_->setBusy(busy);
    if (storagePage_) storagePage_->setBusy(busy);
    if (profilePage_) profilePage_->setBusy(busy);
    if (ingestPage_) ingestPage_->setBusy(busy);
    if (governancePage_) governancePage_->setBusy(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, feRefreshBtn_, beRefreshBtn_, cnRefreshBtn_, brokerRefreshBtn_,
        loadRefreshBtn_, cancelLoadBtn_, rlRefreshBtn_, rlPauseBtn_, rlResumeBtn_, rlStopBtn_,
        replicaLoadBtn_, dataLoadBtn_, repairExecBtn_, setReplicaExecBtn_,
        compactionProcBtn_, tabletsLoadBtn_, procLoadBtn_, killExecBtn_, rgLoadBtn_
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

void DorisToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void DorisToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<DorisToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<DorisToolsDialog> self(this);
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

void DorisToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void DorisToolsDialog::runSqlAction(const QString &taskLabel, const QString &sql, const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<DorisToolsDialog> self) {
        const QueryResult res = executeDorisDbaSql(prof, sql, cancel);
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

void DorisToolsDialog::runFetchSql(const QString &taskLabel, const QString &sqlComment, const QString &sql,
                                   int maxRows, std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<DorisToolsDialog> self) mutable {
        const QueryResult res = executeDorisDbaSql(prof, sql, cancel, limits);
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

void DorisToolsDialog::previewSqlText(const QString &comment, const QString &sql, const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

namespace {
template <typename Builder>
void runPreviewChecked(Builder &&buildSql, const std::function<void(const QString &)> &onOk,
                       const std::function<void(const QString &)> &onErr) {
    try {
        onOk(buildSql());
    } catch (const std::exception &e) {
        onErr(QString::fromUtf8(e.what()));
    }
}
} // namespace

void DorisToolsDialog::previewFrontendsSql() { previewSqlText(QStringLiteral("Frontends"), buildDorisShowFrontendsSql(), trText(QStringLiteral("已生成 FE 节点查询 SQL 预览"))); }
void DorisToolsDialog::previewBackendsSql() { previewSqlText(QStringLiteral("Backends"), buildDorisDbaShowBackendsSql(), trText(QStringLiteral("已生成 BE 节点查询 SQL 预览"))); }
void DorisToolsDialog::previewComputeNodesSql() { previewSqlText(QStringLiteral("Compute Nodes"), buildDorisShowComputeNodesSql(), trText(QStringLiteral("已生成 Compute Nodes 查询 SQL 预览"))); }

void DorisToolsDialog::previewCancelLoadSql() {
    runPreviewChecked([this] { return buildDorisCancelLoadSql(cancelLoadDbInput_->text(), cancelLoadLabelInput_->text()); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Cancel Load"), sql, trText(QStringLiteral("已生成取消导入 SQL 预览"))); },
                      [this](const QString &err) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(err)); setStatusMessage(err, QStringLiteral("danger")); });
}

void DorisToolsDialog::previewRoutineLoadActionSql(DorisRoutineLoadAction action) {
    runPreviewChecked([this, action] { return buildDorisRoutineLoadActionSql(action, rlActionDbInput_->text(), rlActionJobInput_->text()); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Routine Load Action"), sql, trText(QStringLiteral("已生成 Routine Load 操作 SQL 预览"))); },
                      [this](const QString &err) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(err)); setStatusMessage(err, QStringLiteral("danger")); });
}

void DorisToolsDialog::previewRepairTableSql() {
    runPreviewChecked([this] { return buildDorisAdminRepairTableSql(repairDbInput_->text(), repairTableInput_->text(), splitPartitions(repairPartitionsInput_->text())); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Admin Repair Table"), sql, trText(QStringLiteral("已生成表修复 SQL 预览"))); },
                      [this](const QString &err) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(err)); setStatusMessage(err, QStringLiteral("danger")); });
}

void DorisToolsDialog::previewSetReplicaStatusSql() {
    qint64 tabletId = 0, backendId = 0;
    if (!parsePositiveId(setReplicaTabletInput_->text(), &tabletId) || !parsePositiveId(setReplicaBackendInput_->text(), &backendId)) {
        const QString msg = trText(QStringLiteral("Tablet ID 与 Backend ID 必须为有效的正整数"));
        appendConsole(msg); setStatusMessage(msg, QStringLiteral("danger")); return;
    }
    runPreviewChecked([this, tabletId, backendId] { return buildDorisAdminSetReplicaStatusSql(tabletId, backendId, setReplicaStatusSelect_->currentData().toString()); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Admin Set Replica Status"), sql, trText(QStringLiteral("已生成副本状态标记 SQL 预览"))); },
                      [this](const QString &err) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(err)); setStatusMessage(err, QStringLiteral("danger")); });
}

void DorisToolsDialog::previewKillSql() {
    qint64 connId = 0;
    if (!parsePositiveId(killIdInput_->text(), &connId)) {
        const QString msg = trText(QStringLiteral("会话 ID 必须为有效的正整数"));
        appendConsole(msg); setStatusMessage(msg, QStringLiteral("danger")); return;
    }
    runPreviewChecked([this, connId] { return buildDorisKillSql(connId, killQueryOnlyCheck_->isChecked()); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Kill Session"), sql, trText(QStringLiteral("已生成查杀 SQL 预览"))); },
                      [this](const QString &err) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(err)); setStatusMessage(err, QStringLiteral("danger")); });
}

void DorisToolsDialog::onRefreshStatus() { onRefreshBackends(); }

void DorisToolsDialog::onRefreshFrontends() {
    runFetchSql(trText(QStringLiteral("正在读取 FE 节点信息")), QStringLiteral("Frontends"), buildDorisShowFrontendsSql(), 200,
                [this](const QueryResult &res) { const auto items = parseDorisFrontends(res); populateFrontendsTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个 FE 节点")).arg(int(items.size()))); });
}
void DorisToolsDialog::onRefreshBackends() {
    runFetchSql(trText(QStringLiteral("正在读取 BE 节点与磁盘状态")), QStringLiteral("Backends"), buildDorisDbaShowBackendsSql(), 200,
                [this](const QueryResult &res) { const auto items = parseDorisDbaBackends(res); populateBackendsTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个 BE 节点")).arg(int(items.size()))); });
}
void DorisToolsDialog::onRefreshComputeNodes() {
    runFetchSql(trText(QStringLiteral("正在读取 Compute Nodes 状态")), QStringLiteral("Compute Nodes"), buildDorisShowComputeNodesSql(), 200,
                [this](const QueryResult &res) { const auto items = parseDorisComputeNodes(res); populateComputeNodesTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个计算节点")).arg(int(items.size()))); });
}
void DorisToolsDialog::onRefreshBrokers() {
    runFetchSql(trText(QStringLiteral("正在读取 Broker 节点状态")), QStringLiteral("Broker"), buildDorisShowBrokerSql(), 200,
                [this](const QueryResult &res) { const auto items = parseDorisBrokers(res); populateBrokersTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个 Broker 节点")).arg(int(items.size()))); });
}

void DorisToolsDialog::onPreviewLoadSql() {
    runPreviewChecked([this] { return buildDorisShowLoadSql(loadDbInput_->text(), loadStateSelect_->currentData().toString(), loadLabelFilterInput_->text(), loadLimitSpin_->value()); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Show Load"), sql, trText(QStringLiteral("已生成导入作业查询 SQL 预览"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onLoadJobs() {
    const int limit = loadLimitSpin_->value();
    runPreviewChecked([this, limit] { return buildDorisShowLoadSql(loadDbInput_->text(), loadStateSelect_->currentData().toString(), loadLabelFilterInput_->text(), limit); },
                      [this, limit](const QString &sql) { runFetchSql(trText(QStringLiteral("正在读取导入作业")), QStringLiteral("Show Load"), sql, std::max(200, limit), [this](const QueryResult &res) { loadEntries_ = parseDorisLoadJobs(res); populateLoadJobsTable(loadEntries_); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条导入作业")).arg(int(loadEntries_.size()))); }); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onCancelLoad() {
    runPreviewChecked([this] { return buildDorisCancelLoadSql(cancelLoadDbInput_->text(), cancelLoadLabelInput_->text()); },
                      [this](const QString &sql) { runSqlAction(trText(QStringLiteral("正在取消导入作业")), sql, trText(QStringLiteral("完成"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onPreviewRoutineLoadSql() {
    runPreviewChecked([this] { return buildDorisShowRoutineLoadSql(rlDbInput_->text(), rlJobInput_->text(), rlIncludeAllCheck_->isChecked()); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Show Routine Load"), sql, trText(QStringLiteral("已生成 Routine Load 查询 SQL 预览"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onLoadRoutineJobs() {
    runPreviewChecked([this] { return buildDorisShowRoutineLoadSql(rlDbInput_->text(), rlJobInput_->text(), rlIncludeAllCheck_->isChecked()); },
                      [this](const QString &sql) { runFetchSql(trText(QStringLiteral("正在读取 Routine Load 作业")), QStringLiteral("Show Routine Load"), sql, 200, [this](const QueryResult &res) { routineEntries_ = parseDorisRoutineLoads(res); populateRoutineLoadsTable(routineEntries_); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条 Routine Load 作业")).arg(int(routineEntries_.size()))); }); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onExecuteRoutineLoadAction(DorisRoutineLoadAction action) {
    runPreviewChecked([this, action] { return buildDorisRoutineLoadActionSql(action, rlActionDbInput_->text(), rlActionJobInput_->text()); },
                      [this](const QString &sql) { runSqlAction(trText(QStringLiteral("正在执行 Routine Load 操作")), sql, trText(QStringLiteral("完成"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void DorisToolsDialog::onPreviewReplicaStatusSql() {
    runPreviewChecked([this] { return buildDorisShowReplicaStatusSql(replicaDbInput_->text(), replicaTableInput_->text(), replicaPartitionInput_->text(), replicaUnhealthyCheck_->isChecked()); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Admin Show Replica Status"), sql, trText(QStringLiteral("已生成副本检查 SQL 预览"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onLoadReplicaStatus() {
    runPreviewChecked([this] { return buildDorisShowReplicaStatusSql(replicaDbInput_->text(), replicaTableInput_->text(), replicaPartitionInput_->text(), replicaUnhealthyCheck_->isChecked()); },
                      [this](const QString &sql) { runFetchSql(trText(QStringLiteral("正在检查副本健康状态")), QStringLiteral("Admin Show Replica Status"), sql, 500, [this](const QueryResult &res) { replicaEntries_ = parseDorisReplicaStatus(res); populateReplicaStatusTable(replicaEntries_); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条副本记录")).arg(int(replicaEntries_.size()))); }); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onPreviewShowDataSql() {
    runPreviewChecked([this] { return buildDorisShowDataSql(dataDbInput_->text(), dataTableInput_->text()); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Show Data"), sql, trText(QStringLiteral("已生成容量查询 SQL 预览"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onLoadDataSizes() {
    runPreviewChecked([this] { return buildDorisShowDataSql(dataDbInput_->text(), dataTableInput_->text()); },
                      [this](const QString &sql) { runFetchSql(trText(QStringLiteral("正在查询数据容量分布")), QStringLiteral("Show Data"), sql, 500, [this](const QueryResult &res) { const auto items = parseDorisDataSizes(res); populateDataSizeTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条容量记录")).arg(int(items.size()))); }); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onExecuteRepairTable() {
    runPreviewChecked([this] { return buildDorisAdminRepairTableSql(repairDbInput_->text(), repairTableInput_->text(), splitPartitions(repairPartitionsInput_->text())); },
                      [this](const QString &sql) { runSqlAction(trText(QStringLiteral("正在提交表修复任务")), sql, trText(QStringLiteral("完成"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onExecuteSetReplicaStatus() {
    qint64 tabletId = 0, backendId = 0;
    if (!parsePositiveId(setReplicaTabletInput_->text(), &tabletId) || !parsePositiveId(setReplicaBackendInput_->text(), &backendId)) {
        setStatusMessage(trText(QStringLiteral("Tablet ID 与 Backend ID 必须为有效的正整数")), QStringLiteral("danger")); return;
    }
    runPreviewChecked([this, tabletId, backendId] { return buildDorisAdminSetReplicaStatusSql(tabletId, backendId, setReplicaStatusSelect_->currentData().toString()); },
                      [this](const QString &sql) { runSqlAction(trText(QStringLiteral("正在更新副本状态")), sql, trText(QStringLiteral("完成"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void DorisToolsDialog::onPreviewCompactionsProcSql() { previewSqlText(QStringLiteral("Compactions"), buildDorisCompactionsProcSql(), trText(QStringLiteral("已生成 Compaction 概览 SQL 预览"))); }
void DorisToolsDialog::onLoadCompactionsProc() {
    runFetchSql(trText(QStringLiteral("正在读取 Compaction 概览")), QStringLiteral("Compactions"), buildDorisCompactionsProcSql(), 200,
                [this](const QueryResult &res) { const auto items = parseDorisCompactions(res); populateCompactionsTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条 Compaction 记录")).arg(int(items.size()))); });
}
void DorisToolsDialog::onPreviewTabletsSql() {
    runPreviewChecked([this] { return buildDorisShowTabletsSql(tabletDbInput_->text(), tabletTableInput_->text(), tabletLimitSpin_->value()); },
                      [this](const QString &sql) { previewSqlText(QStringLiteral("Show Tablets"), sql, trText(QStringLiteral("已生成 Tablets 查询 SQL 预览"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onLoadTablets() {
    const int limit = tabletLimitSpin_->value();
    runPreviewChecked([this, limit] { return buildDorisShowTabletsSql(tabletDbInput_->text(), tabletTableInput_->text(), limit); },
                      [this, limit](const QString &sql) { runFetchSql(trText(QStringLiteral("正在读取 Tablet 详情")), QStringLiteral("Show Tablets"), sql, std::max(200, limit), [this](const QueryResult &res) { const auto items = parseDorisCompactions(res); populateCompactionsTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个 Tablet")).arg(int(items.size()))); }); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onLoadProcesslist() {
    runFetchSql(trText(QStringLiteral("正在读取活跃会话列表")), QStringLiteral("Processlist"), buildDorisShowProcesslistSql(), 500,
                [this](const QueryResult &res) { processEntries_ = parseDorisProcesslist(res); populateProcesslistTable(processEntries_); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个活跃会话")).arg(int(processEntries_.size()))); });
}
void DorisToolsDialog::onExecuteKill() {
    qint64 connId = 0;
    if (!parsePositiveId(killIdInput_->text(), &connId)) { setStatusMessage(trText(QStringLiteral("会话 ID 必须为有效的正整数")), QStringLiteral("danger")); return; }
    runPreviewChecked([this, connId] { return buildDorisKillSql(connId, killQueryOnlyCheck_->isChecked()); },
                      [this](const QString &sql) { runSqlAction(trText(QStringLiteral("正在查杀目标会话")), sql, trText(QStringLiteral("完成"))); },
                      [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void DorisToolsDialog::onPreviewResourceGroupsSql() { previewSqlText(QStringLiteral("Resource Groups"), buildDorisShowResourceGroupsSql(rgAllCheck_->isChecked()), trText(QStringLiteral("已生成资源组查询 SQL 预览"))); }
void DorisToolsDialog::onLoadResourceGroups() {
    runFetchSql(trText(QStringLiteral("正在读取资源组配置")), QStringLiteral("Resource Groups"), buildDorisShowResourceGroupsSql(rgAllCheck_->isChecked()), 200,
                [this](const QueryResult &res) { const auto items = parseDorisResourceGroups(res); populateResourceGroupsTable(items); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条资源组记录")).arg(int(items.size()))); });
}

void DorisToolsDialog::populateFrontendsTable(const QVector<DorisFrontendInfo> &items) {
    frontendTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignL, kAlignL, kAlignR, kAlignR, kAlignR, kAlignC, kAlignC, kAlignC, kAlignL, kAlignL, kAlignL};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &fe = items.at(r);
        setRowValues(frontendTable_, r, QStringList{fe.name, fe.host, numText(fe.queryPort), numText(fe.httpPort), numText(fe.rpcPort),
                                                    fe.role, boolLabel(fe.isMaster), boolLabel(fe.alive), fe.version, fe.lastHeartbeat, fe.errMsg}, aligns);
    }
}

void DorisToolsDialog::populateBackendsTable(const QVector<DorisBackendInfo> &items) {
    backendTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignR, kAlignL, kAlignC, kAlignC, kAlignR, kAlignR, kAlignR, kAlignR, kAlignR, kAlignR, kAlignL, kAlignL};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &be = items.at(r);
        setRowValues(backendTable_, r, QStringList{numText(be.backendId), be.host, boolLabel(be.alive), boolLabel(be.systemDecommissioned),
                                                   numText(be.tabletNum), be.dataUsedCapacity, be.availCapacity, be.totalCapacity,
                                                   QStringLiteral("%1%").arg(fixedText(be.usedPct, 1)),
                                                   QStringLiteral("%1%").arg(fixedText(be.maxDiskUsedPct, 1)), be.tag, be.version}, aligns);
    }
}

void DorisToolsDialog::populateComputeNodesTable(const QVector<DorisComputeNodeInfo> &items) {
    computeTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignR, kAlignL, kAlignC, kAlignR, kAlignR, kAlignL, kAlignL, kAlignL, kAlignL};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &cn = items.at(r);
        setRowValues(computeTable_, r, QStringList{numText(cn.computeNodeId), cn.host, boolLabel(cn.alive), numText(cn.bePort),
                                                   numText(cn.httpPort), cn.version, cn.tag, cn.lastHeartbeat, cn.errMsg}, aligns);
    }
}

void DorisToolsDialog::populateBrokersTable(const QVector<DorisBrokerInfo> &items) {
    brokerTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignL, kAlignL, kAlignR, kAlignC, kAlignL, kAlignL};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &br = items.at(r);
        setRowValues(brokerTable_, r, QStringList{br.name, br.host, numText(br.port), boolLabel(br.alive), br.lastHeartbeat, br.errMsg}, aligns);
    }
}

void DorisToolsDialog::populateLoadJobsTable(const QVector<DorisLoadJobInfo> &items) {
    loadTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignL, kAlignL, kAlignC, kAlignL, kAlignC, kAlignL, kAlignL, kAlignL};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &j = items.at(r);
        setRowValues(loadTable_, r, QStringList{j.jobId, j.label, j.state, j.progress, j.type, j.createTime, j.loadFinishTime, j.errorMsg}, aligns);
    }
    if (jobMonitor_) {
        QVector<OlapLoadJobEntry> jobs;
        jobs.reserve(int(items.size()));
        for (int r = 0; r < int(items.size()); ++r) {
            const auto &j = items.at(r);
            OlapLoadJobEntry e;
            e.jobId = j.jobId;
            e.label = j.label;
            e.state = j.state;
            e.progress = (j.state.compare(QStringLiteral("FINISHED"), Qt::CaseInsensitive) == 0) ? 100.0 : 0.0;
            e.errorMsg = j.errorMsg;
            e.createdAt = j.createTime;
            jobs.append(e);
        }
        jobMonitor_->setJobs(jobs);
    }
}

void DorisToolsDialog::populateRoutineLoadsTable(const QVector<DorisRoutineLoadInfo> &items) {
    rlTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignL, kAlignL, kAlignL, kAlignL, kAlignC, kAlignC, kAlignR, kAlignL, kAlignL};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRowValues(rlTable_, r, QStringList{e.id, e.name, e.dbName, e.tableName, e.state, e.dataSourceType,
                                              numText(e.currentTaskNum), e.progress, e.reasonOfStateChanged}, aligns);
    }
}

void DorisToolsDialog::populateReplicaStatusTable(const QVector<DorisReplicaStatusInfo> &items) {
    replicaTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignR, kAlignR, kAlignR, kAlignR, kAlignR, kAlignR, kAlignR, kAlignR, kAlignC, kAlignC, kAlignC};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRowValues(replicaTable_, r, QStringList{numText(e.tabletId), numText(e.replicaId), numText(e.backendId), numText(e.version),
                                                   numText(e.lastFailedVersion), numText(e.versionCount), numText(e.dataSize),
                                                   numText(e.rowCount), e.state, boolLabel(e.isBad), e.status}, aligns);
    }
    if (skewWidget_) {
        QVector<OlapPartitionHealth> healthRows;
        healthRows.reserve(int(items.size()));
        for (int r = 0; r < int(items.size()); ++r) {
            const auto &e = items.at(r);
            OlapPartitionHealth h;
            h.table = replicaTableInput_ ? replicaTableInput_->text().trimmed() : QString();
            h.partition = QStringLiteral("tablet_%1").arg(e.tabletId);
            h.rows = e.rowCount;
            h.bytes = e.dataSize;
            h.partsOrTablets = 1;
            h.compactionScore = double(e.versionCount);
            healthRows.append(h);
        }
        skewWidget_->setPartitionData(healthRows);
    }
}

void DorisToolsDialog::populateDataSizeTable(const QVector<DorisDataSizeInfo> &items) {
    dataTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignL, kAlignL, kAlignR, kAlignR, kAlignR, kAlignR};
    qint64 totalRows = 0;
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &d = items.at(r);
        totalRows += std::max<qint64>(0, d.rowCount);
        setRowValues(dataTable_, r, QStringList{d.tableName, d.indexName, d.size, d.replicaCount, d.remoteSize, numText(d.rowCount)}, aligns);
    }
    if (dataSummaryLabel_)
        dataSummaryLabel_->setText(trText(QStringLiteral("共 %1 条容量明细，累计行数：%2")).arg(int(items.size())).arg(totalRows));
}

void DorisToolsDialog::populateCompactionsTable(const QVector<DorisCompactionInfo> &items) {
    compactionTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignR, kAlignR, kAlignR, kAlignR, kAlignR, kAlignC, kAlignL};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &c = items.at(r);
        setRowValues(compactionTable_, r, QStringList{numText(c.tabletId), numText(c.backendId), numText(c.versionCount),
                                                      c.dataSize, numText(c.rowCount), c.state, c.compactionStatus}, aligns);
    }
}

void DorisToolsDialog::populateProcesslistTable(const QVector<DorisProcessInfo> &items) {
    processTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignR, kAlignL, kAlignL, kAlignL, kAlignC, kAlignR, kAlignL, kAlignL};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &p = items.at(r);
        setRowValues(processTable_, r, QStringList{numText(p.id), p.user, p.host, p.db, p.command, numText(p.timeSec),
                                                   p.state, p.info.simplified().left(200)}, aligns);
    }
}

void DorisToolsDialog::populateResourceGroupsTable(const QVector<DorisResourceGroupInfo> &items) {
    rgTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kAlignL, kAlignL, kAlignR, kAlignL, kAlignL, kAlignL, kAlignL};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &g = items.at(r);
        const QString extra = g.classifiers.isEmpty() ? g.properties : g.classifiers;
        setRowValues(rgTable_, r, QStringList{g.name, g.id, g.cpuWeight, g.memLimit, g.concurrencyLimit, g.bigQueryLimit, extra}, aligns);
    }
}

void DorisToolsDialog::previewStreamLoadCurl() {
    if (!streamLoadPage_)
        return;
    const DorisStreamLoadRequest req = streamLoadPage_->buildRequest();
    const QString curl = buildDorisStreamLoadCurlPreview(req, profile_.user);
    if (curl.isEmpty()) {
        setStatusMessage(trText(QStringLiteral("请先填写主机、HTTP 端口、数据库与表名。")), QStringLiteral("danger"));
        return;
    }
    previewSqlText(trText(QStringLiteral("Stream Load curl 预览（已隐藏密码）")), curl,
                   trText(QStringLiteral("已生成 Stream Load curl 命令预览")));
}

QWidget *DorisToolsDialog::buildStreamLoadPage() {
    auto onPreview = [this](const DorisStreamLoadRequest &) { previewStreamLoadCurl(); };
    auto onExecute = [this](const DorisStreamLoadRequest &req) {
        if (busy_)
            return;
        startWorker(trText(QStringLiteral("Stream Load 导入")), [prof = profile_, req](const Cancellation &cancel, QPointer<DorisToolsDialog> self) {
            const DorisStreamLoadResult res = executeDorisStreamLoad(prof, req, cancel);
            if (!self)
                return;
            QMetaObject::invokeMethod(self.data(), [self, res] {
                if (!self)
                    return;
                self->setBusy(false);
                if (res.cancelled) {
                    self->setStatusMessage(trText(QStringLiteral("操作已停止")));
                    return;
                }
                const QString summary = trText(QStringLiteral("HTTP %1 · 状态 %2 · 总行数 %3 · 导入 %4 · 过滤 %5 · 耗时 %6 ms"))
                    .arg(res.httpStatus).arg(res.status).arg(res.numberTotalRows)
                    .arg(res.numberLoadedRows).arg(res.numberFilteredRows).arg(res.loadTimeMs);
                self->appendConsole(summary + (res.message.isEmpty() ? QString{} : QLatin1Char('\n') + res.message));
                self->setStatusMessage(summary, res.success ? QStringLiteral("ok") : QStringLiteral("danger"));
                self->setHeaderBadge(res.success ? trText(QStringLiteral("导入成功")) : trText(QStringLiteral("导入失败")),
                                     res.success ? QStringLiteral("ok") : QStringLiteral("danger"));
            }, Qt::QueuedConnection);
        });
    };
    streamLoadPage_ = new DorisStreamLoadPage(profile_, onPreview, onExecute, pages_);
    return wrapInScrollPage(streamLoadPage_);
}

} // namespace quesail::ui
