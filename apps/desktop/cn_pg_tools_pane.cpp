// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cn_pg_tools_pane.hpp"

#include "dba_cluster_attach.hpp"
#include "main_window.hpp"
#include "opengauss_cluster_pages.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"
#include "workspace_tabs.hpp"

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
#include <QSizePolicy>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <stdexcept>

namespace quesail::ui {
namespace {

QTableWidgetItem *makeTextItem(const QString &text, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(align);
    return item;
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("localhost") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("postgres") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4").arg(name, host).arg(profile.port).arg(db);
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

QString healthBadgeText(const QString &level) {
    if (level == QLatin1String("warning"))
        return trText(QStringLiteral("注意"));
    if (level == QLatin1String("info"))
        return trText(QStringLiteral("提示"));
    return trText(QStringLiteral("正常"));
}

QLabel *makeLeftLabel(const QString &text, int minWidth, QWidget *parent, bool muted = false) {
    auto *lbl = new QLabel(text, parent);
    lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    if (minWidth > 0)
        lbl->setMinimumWidth(minWidth);
    if (muted)
        lbl->setProperty("muted", true);
    return lbl;
}

void setExpandingWidth(QWidget *w) {
    if (w)
        w->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

} // namespace

CnPgToolsPane::CnPgToolsPane(const ConnectionProfile &profile, bool embeddedInTab, QWidget *parent)
    : WorkspacePane(parent), profile_(profile), embeddedInTab_(embeddedInTab) {
    kind = WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = profile_.database;
    setObjectName(QStringLiteral("cnPgToolsPane"));

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

CnPgToolsPane::~CnPgToolsPane() {
    if (activeCancel_)
        activeCancel_->store(true);
}

QString CnPgToolsPane::connectionKey() const {
    if (!profile_.id.trimmed().isEmpty())
        return profile_.id.trimmed();
    return QStringLiteral("%1|%2|%3|%4")
        .arg(databaseKindKey(profile_.driver), profile_.host.trimmed())
        .arg(profile_.port)
        .arg(profile_.database.trimmed());
}

QJsonObject CnPgToolsPane::sessionState() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("tool"), QStringLiteral("cnPgDbaTools"));
    obj.insert(QStringLiteral("profileId"), profile_.id);
    obj.insert(QStringLiteral("database"), profile_.database);
    obj.insert(QStringLiteral("page"), currentPageIndex());
    return obj;
}

void CnPgToolsPane::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    root->addWidget(buildHeaderCard());

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    // Top pane: 188px sidebar + stacked pages
    auto *topPane = new QWidget(splitter);
    auto *topLayout = new QHBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(10);

    sidebar_ = new CategoryList(topPane);
    sidebar_->setObjectName(QStringLiteral("cnPgSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItem(trText(QStringLiteral("兼容模式与参数体检")));
    sidebar_->addItem(trText(QStringLiteral("WDR 与慢 SQL 诊断")));
    sidebar_->addItem(trText(QStringLiteral("主备复制与锁查杀")));
    sidebar_->addItem(trText(QStringLiteral("表空间与逻辑备份")));
    if (isGaussFamilyEngine(profile_.driver)) {
        sidebar_->addItem(trText(QStringLiteral("集群监控与资源")));
        sidebar_->addItem(trText(QStringLiteral("集群 SQL 广播")));
    }
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("cnPgPages"));
    pages_->addWidget(buildCompatibilityAndParamsPage());
    pages_->addWidget(buildWdrAndSlowSqlPage());
    pages_->addWidget(buildReplicationAndLocksPage());
    pages_->addWidget(buildTablespaceAndBackupPage());
    if (isGaussFamilyEngine(profile_.driver)) {
        clusterBroadcastPage_ = new ClusterSqlBroadcastPage(
            profile_, [this](const QString &msg) { appendConsole(msg); }, pages_);
        clusterMonitorPage_ = new OpenGaussClusterMonitorPage(
            profile_,
            [this](const QString &msg) { appendConsole(msg); },
            [this](const OpenGaussNodeRoleInfo &role) {
                if (!roleBadge_) return;
                roleBadge_->setText(role.role);
                const QString badgeKind = role.role == QLatin1String("Primary") ? QStringLiteral("success")
                    : role.role.contains(QLatin1String("Standby")) ? QStringLiteral("warning")
                    : QStringLiteral("info");
                roleBadge_->setProperty("badgeKind", badgeKind);
                if (auto *st = roleBadge_->style()) {
                    st->unpolish(roleBadge_);
                    st->polish(roleBadge_);
                }
            },
            [this](const QVector<OpenGaussClusterMember> &members) {
                if (clusterBroadcastPage_) clusterBroadcastPage_->mergeDiscoveredMembers(members);
            },
            pages_);
        pages_->addWidget(clusterMonitorPage_);
        pages_->addWidget(clusterBroadcastPage_);
    } else {
        attachClusterPagesToDbaDialog(sidebar_, pages_, profile_, [this](const QString &msg) { appendConsole(msg); });
    }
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

QFrame *CnPgToolsPane::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *CnPgToolsPane::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *CnPgToolsPane::makeStyledTable(const QStringList &headers,
                                             const QVector<int> &widths,
                                             QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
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
    autoFitTableColumns(table);
    return table;
}

QWidget *CnPgToolsPane::buildHeaderCard() {
    auto *card = makeCard(this);
    card->setObjectName(QStringLiteral("cnPgHeaderCard"));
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

    const QString engineName = cnPgEngineDisplayName(profile_.driver);
    headerTitleLabel_ = new QLabel(trText(QStringLiteral("%1 DBA 工具箱")).arg(engineName), card);
    headerTitleLabel_->setProperty("i18nSkip", true);
    applyRelativeFont(headerTitleLabel_, 3, true);
    textCol->addWidget(headerTitleLabel_);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(engineName, QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("cnPgEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    if (isGaussFamilyEngine(profile_.driver)) {
        roleBadge_ = makeBadgeLabel(QStringLiteral("—"), QStringLiteral("default"), card);
        roleBadge_->setObjectName(QStringLiteral("cnPgRoleBadge"));
        roleBadge_->setProperty("i18nSkip", true);
        layout->addWidget(roleBadge_);
    }

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("cnPgStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("cnPgRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *CnPgToolsPane::buildCompatibilityAndParamsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Version & Compatibility Mode (left-aligned 2-column grid)
    auto *compatCard = makeCard(container);
    auto *cLayout = new QVBoxLayout(compatCard);
    cLayout->setContentsMargins(16, 16, 16, 16);
    cLayout->setSpacing(12);

    auto *cTitle = new QLabel(trText(QStringLiteral("版本与兼容模式检测")), compatCard);
    applyRelativeFont(cTitle, 1, true);
    cLayout->addWidget(cTitle);

    auto *cGrid = new QGridLayout();
    cGrid->setContentsMargins(0, 2, 0, 0);
    cGrid->setHorizontalSpacing(16);
    cGrid->setVerticalSpacing(8);
    cGrid->setColumnStretch(0, 0);
    cGrid->setColumnStretch(1, 1);

    auto addAttrRow = [&](int row, const QString &labelText, QLabel *val) {
        cGrid->addWidget(makeLeftLabel(labelText, 88, compatCard, true), row, 0, Qt::AlignLeft | Qt::AlignTop);
        val->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        val->setTextInteractionFlags(Qt::TextSelectableByMouse);
        cGrid->addWidget(val, row, 1, Qt::AlignLeft | Qt::AlignVCenter);
    };

    compatVersionVal_ = new QLabel(QStringLiteral("-"), compatCard);
    compatVersionVal_->setProperty("i18nSkip", true);
    compatVersionVal_->setWordWrap(true);
    compatVersionVal_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    compatDbVal_ = new QLabel(QStringLiteral("-"), compatCard);
    compatDbVal_->setProperty("i18nSkip", true);
    compatModeVal_ = new QLabel(QStringLiteral("-"), compatCard);
    compatModeVal_->setProperty("i18nSkip", true);
    compatEncodingVal_ = new QLabel(QStringLiteral("-"), compatCard);
    compatEncodingVal_->setProperty("i18nSkip", true);
    compatSourceVal_ = new QLabel(
        isKingbaseEngine(profile_.driver)
            ? QStringLiteral("SHOW database_mode / sys_database")
            : QStringLiteral("pg_database.datcompatibility / SHOW sql_compatibility"),
        compatCard);
    compatSourceVal_->setProperty("i18nSkip", true);
    compatSourceVal_->setProperty("muted", true);

    addAttrRow(0, trText(QStringLiteral("服务器版本")), compatVersionVal_);
    addAttrRow(1, trText(QStringLiteral("当前数据库")), compatDbVal_);
    addAttrRow(2, trText(QStringLiteral("兼容模式")), compatModeVal_);
    addAttrRow(3, trText(QStringLiteral("字符集编码")), compatEncodingVal_);
    addAttrRow(4, trText(QStringLiteral("检测来源")), compatSourceVal_);
    cLayout->addLayout(cGrid);

    auto *cActions = new QHBoxLayout();
    cActions->addStretch(1);
    auto *cPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), compatCard);
    connect(cPreviewBtn, &PushButton::clicked, this, [this] { previewCompatibilitySql(); });
    compatLoadBtn_ = new PushButton(trText(QStringLiteral("检测兼容模式")), compatCard);
    compatLoadBtn_->setProperty("primary", true);
    connect(compatLoadBtn_, &PushButton::clicked, this, [this] { onLoadCompatibility(); });
    cActions->addWidget(cPreviewBtn);
    cActions->addWidget(compatLoadBtn_);
    cLayout->addLayout(cActions);
    pageLayout->addWidget(compatCard);

    // Card 2: Key GUC Parameter Health Check
    auto *paramsCard = makeCard(container);
    auto *pLayout = new QVBoxLayout(paramsCard);
    pLayout->setContentsMargins(16, 16, 16, 16);
    pLayout->setSpacing(12);

    auto *pHeader = new QHBoxLayout();
    auto *pTitle = new QLabel(trText(QStringLiteral("关键 GUC 参数体检")), paramsCard);
    applyRelativeFont(pTitle, 1, true);
    pHeader->addWidget(pTitle);
    pHeader->addStretch(1);
    auto *pPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), paramsCard);
    connect(pPreviewBtn, &PushButton::clicked, this, [this] {
        appendConsole(QStringLiteral("-- Key GUC Params SQL\n") + buildCnPgKeyParamsSql(profile_.driver));
        setStatusMessage(trText(QStringLiteral("已生成参数体检 SQL 预览")));
    });
    paramsLoadBtn_ = new PushButton(trText(QStringLiteral("采集参数体检")), paramsCard);
    paramsLoadBtn_->setProperty("primary", true);
    connect(paramsLoadBtn_, &PushButton::clicked, this, [this] { onLoadKeyParams(); });
    pHeader->addWidget(pPreviewBtn);
    pHeader->addWidget(paramsLoadBtn_);
    pLayout->addLayout(pHeader);

    paramsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("参数名")), trText(QStringLiteral("当前值")),
                    trText(QStringLiteral("单位")), trText(QStringLiteral("配置来源")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("健康建议"))},
        QVector<int>{190, 110, 56, 110, 64, 240},
        paramsCard);
    paramsTable_->setMinimumHeight(250);
    pLayout->addWidget(paramsTable_, 1);

    pageLayout->addWidget(paramsCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CnPgToolsPane::buildWdrAndSlowSqlPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    const bool kingbase = isKingbaseEngine(profile_.driver);

    // Card 1: WDR Snapshot Management
    auto *wdrCard = makeCard(container);
    auto *wLayout = new QVBoxLayout(wdrCard);
    wLayout->setContentsMargins(16, 16, 16, 16);
    wLayout->setSpacing(10);

    auto *wTitle = new QLabel(trText(QStringLiteral("WDR 性能快照")), wdrCard);
    applyRelativeFont(wTitle, 1, true);
    wLayout->addWidget(wTitle);

    wdrNoteLabel_ = new QLabel(cnPgTopSqlFallbackNote(profile_.driver), wdrCard);
    wdrNoteLabel_->setProperty("muted", true);
    wdrNoteLabel_->setWordWrap(true);
    wLayout->addWidget(wdrNoteLabel_);

    auto *wBar = new QHBoxLayout();
    wBar->setSpacing(8);
    wBar->addWidget(new QLabel(trText(QStringLiteral("快照条数")), wdrCard));
    wdrLimitSpin_ = new NumberInput(wdrCard);
    wdrLimitSpin_->setRange(1, 200);
    wdrLimitSpin_->setValue(30);
    wBar->addWidget(wdrLimitSpin_);
    wBar->addStretch(1);

    auto *wPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), wdrCard);
    connect(wPreviewBtn, &PushButton::clicked, this, [this] { onPreviewWdrSql(); });
    wdrRefreshBtn_ = new PushButton(trText(QStringLiteral("刷新快照列表")), wdrCard);
    wdrRefreshBtn_->setEnabled(!kingbase);
    connect(wdrRefreshBtn_, &PushButton::clicked, this, [this] { onLoadWdrSnapshots(); });
    wdrCreateBtn_ = new PushButton(trText(QStringLiteral("创建 WDR 快照")), wdrCard);
    wdrCreateBtn_->setProperty("primary", true);
    wdrCreateBtn_->setEnabled(!kingbase);
    connect(wdrCreateBtn_, &PushButton::clicked, this, [this] { onCreateWdrSnapshot(); });
    wBar->addWidget(wPreviewBtn);
    wBar->addWidget(wdrRefreshBtn_);
    wBar->addWidget(wdrCreateBtn_);
    wLayout->addLayout(wBar);

    wdrPermBanner_ = makeCard(wdrCard);
    wdrPermBanner_->setObjectName(QStringLiteral("cnPgWdrPermBanner"));
    auto *pLay = new QVBoxLayout(wdrPermBanner_);
    pLay->setContentsMargins(12, 10, 12, 10); pLay->setSpacing(6);
    auto *pTop = new QHBoxLayout();
    pTop->addWidget(makeBadgeLabel(trText(QStringLiteral("权限不足")), QStringLiteral("warning"), wdrPermBanner_));
    auto *pHint = new QLabel(trText(QStringLiteral("WDR 需要 monitoradmin / sysadmin 权限，可用管理员账号执行以下授权 SQL：")), wdrPermBanner_);
    pHint->setWordWrap(true); pTop->addWidget(pHint, 1);
    auto *copyGrantBtn = new PushButton(trText(QStringLiteral("复制授权 SQL")), wdrPermBanner_);
    copyGrantBtn->setObjectName(QStringLiteral("cnPgCopyWdrGrantBtn"));
    const QString grantSql = buildCnPgWdrGrantGuidanceSql(profile_.user);
    connect(copyGrantBtn, &PushButton::clicked, this, [this, grantSql] {
        if (auto *cb = QApplication::clipboard()) cb->setText(grantSql);
        setStatusMessage(trText(QStringLiteral("已复制 WDR 授权 SQL")));
    });
    pTop->addWidget(copyGrantBtn); pLay->addLayout(pTop);
    auto *grantLabel = new QLabel(grantSql, wdrPermBanner_);
    grantLabel->setObjectName(QStringLiteral("cnPgWdrGrantSql"));
    grantLabel->setProperty("i18nSkip", true);
    grantLabel->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    grantLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pLay->addWidget(grantLabel); wLayout->addWidget(wdrPermBanner_);
    wdrPermBanner_->setVisible(false);

    wdrTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("快照 ID")), trText(QStringLiteral("开始时间")),
                    trText(QStringLiteral("结束时间")), trText(QStringLiteral("状态"))},
        QVector<int>{100, 210, 210, 100},
        wdrCard);
    wdrTable_->setMinimumHeight(125);
    wLayout->addWidget(wdrTable_);
    pageLayout->addWidget(wdrCard);

    // Card 2: Top SQL / Slow SQL
    auto *sqlCard = makeCard(container);
    auto *sLayout = new QVBoxLayout(sqlCard);
    sLayout->setContentsMargins(16, 16, 16, 16);
    sLayout->setSpacing(10);

    auto *sTitle = new QLabel(
        kingbase ? trText(QStringLiteral("Top SQL 诊断（sys_stat_statements）"))
                 : trText(QStringLiteral("Top SQL 诊断（DBE_PERF.statement）")),
        sqlCard);
    applyRelativeFont(sTitle, 1, true);
    sLayout->addWidget(sTitle);

    auto *sBar = new QHBoxLayout();
    sBar->setSpacing(8);
    sBar->addWidget(new QLabel(trText(QStringLiteral("排序指标")), sqlCard));
    topSqlSortSelect_ = new Select(sqlCard);
    topSqlSortSelect_->addItem(trText(QStringLiteral("总耗时")), QStringLiteral("total_time"));
    topSqlSortSelect_->addItem(trText(QStringLiteral("平均耗时")), QStringLiteral("avg_time"));
    topSqlSortSelect_->addItem(trText(QStringLiteral("调用次数")), QStringLiteral("calls"));
    topSqlSortSelect_->addItem(trText(QStringLiteral("返回行数")), QStringLiteral("rows"));
    sBar->addWidget(topSqlSortSelect_);

    sBar->addWidget(new QLabel(trText(QStringLiteral("条数")), sqlCard));
    topSqlLimitSpin_ = new NumberInput(sqlCard);
    topSqlLimitSpin_->setRange(1, 200);
    topSqlLimitSpin_->setValue(50);
    sBar->addWidget(topSqlLimitSpin_);
    sBar->addStretch(1);

    auto *sPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), sqlCard);
    connect(sPreviewBtn, &PushButton::clicked, this, [this] { onPreviewTopSql(); });
    topSqlLoadBtn_ = new PushButton(trText(QStringLiteral("读取 Top SQL")), sqlCard);
    topSqlLoadBtn_->setProperty("primary", true);
    connect(topSqlLoadBtn_, &PushButton::clicked, this, [this] { onLoadTopSql(); });
    sBar->addWidget(sPreviewBtn);
    sBar->addWidget(topSqlLoadBtn_);
    sLayout->addLayout(sBar);

    topSqlTable_ = makeStyledTable(
        QStringList{QStringLiteral("SQL ID"), trText(QStringLiteral("调用次数")),
                    trText(QStringLiteral("总耗时(ms)")), trText(QStringLiteral("平均耗时(ms)")),
                    trText(QStringLiteral("返回行")), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("数据库")), trText(QStringLiteral("SQL 摘要"))},
        QVector<int>{106, 78, 94, 98, 72, 86, 86, 220},
        sqlCard);
    topSqlTable_->setMinimumHeight(210);
    sLayout->addWidget(topSqlTable_, 1);

    pageLayout->addWidget(sqlCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CnPgToolsPane::buildReplicationAndLocksPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Streaming Replication
    auto *replCard = makeCard(container);
    auto *rLayout = new QVBoxLayout(replCard);
    rLayout->setContentsMargins(16, 16, 16, 16);
    rLayout->setSpacing(10);

    auto *rHeader = new QHBoxLayout();
    auto *rTitle = new QLabel(trText(QStringLiteral("主备流复制状态")), replCard);
    applyRelativeFont(rTitle, 1, true);
    rHeader->addWidget(rTitle);
    rHeader->addStretch(1);
    auto *rPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), replCard);
    connect(rPreviewBtn, &PushButton::clicked, this, [this] { onPreviewReplicationSql(); });
    replLoadBtn_ = new PushButton(trText(QStringLiteral("刷新复制状态")), replCard);
    replLoadBtn_->setProperty("primary", true);
    connect(replLoadBtn_, &PushButton::clicked, this, [this] { onLoadReplication(); });
    rHeader->addWidget(rPreviewBtn);
    rHeader->addWidget(replLoadBtn_);
    rLayout->addLayout(rHeader);

    replTable_ = makeStyledTable(
        QStringList{QStringLiteral("PID"), trText(QStringLiteral("应用名")),
                    trText(QStringLiteral("客户端地址")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("同步模式")), trText(QStringLiteral("回放延迟")),
                    trText(QStringLiteral("写入延迟")), trText(QStringLiteral("刷盘延迟")),
                    trText(QStringLiteral("发送 LSN")), trText(QStringLiteral("回放 LSN"))},
        QVector<int>{66, 110, 110, 82, 82, 86, 86, 86, 110, 110},
        replCard);
    replTable_->setMinimumHeight(140);
    rLayout->addWidget(replTable_);
    pageLayout->addWidget(replCard);

    // Card 2: Lock Wait Chain & Kill Session
    auto *lockCard = makeCard(container);
    auto *lLayout = new QVBoxLayout(lockCard);
    lLayout->setContentsMargins(16, 16, 16, 16);
    lLayout->setSpacing(10);

    auto *lHeader = new QHBoxLayout();
    auto *lTitle = new QLabel(trText(QStringLiteral("锁等待链与会话查杀")), lockCard);
    applyRelativeFont(lTitle, 1, true);
    lHeader->addWidget(lTitle);
    lHeader->addStretch(1);
    auto *lPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), lockCard);
    connect(lPreviewBtn, &PushButton::clicked, this, [this] { onPreviewLockWaitSql(); });
    lockLoadBtn_ = new PushButton(trText(QStringLiteral("扫描锁等待")), lockCard);
    lockLoadBtn_->setProperty("primary", true);
    connect(lockLoadBtn_, &PushButton::clicked, this, [this] { onLoadLockWaits(); });
    lHeader->addWidget(lPreviewBtn);
    lHeader->addWidget(lockLoadBtn_);
    lLayout->addLayout(lHeader);

    lockTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("阻塞 PID")), trText(QStringLiteral("等待用户")),
                    trText(QStringLiteral("等待 SQL")), trText(QStringLiteral("持锁 PID")),
                    trText(QStringLiteral("持锁用户")), trText(QStringLiteral("持锁 SQL")),
                    trText(QStringLiteral("等待事件")), trText(QStringLiteral("锁模式")),
                    trText(QStringLiteral("对象"))},
        QVector<int>{74, 80, 150, 74, 80, 150, 96, 94, 110},
        lockCard);
    lockTable_->setMinimumHeight(180);
    connect(lockTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row < 0 || row >= int(lockEntries_.size()) || !targetPidSpin_)
            return;
        const auto &e = lockEntries_.at(row);
        targetPidSpin_->setValue(int(e.blockingPid > 0 ? e.blockingPid : e.blockedPid));
    });
    lLayout->addWidget(lockTable_);

    auto *killRow = new QHBoxLayout();
    killRow->setSpacing(8);
    killRow->addWidget(new QLabel(trText(QStringLiteral("目标会话 PID")), lockCard));
    targetPidSpin_ = new NumberInput(lockCard);
    targetPidSpin_->setRange(1, 2147483647);
    targetPidSpin_->setValue(1);
    killRow->addWidget(targetPidSpin_);
    killRow->addStretch(1);

    auto *previewCancelBtn = new PushButton(trText(QStringLiteral("预览查杀 SQL")), lockCard);
    connect(previewCancelBtn, &PushButton::clicked, this, [this] { onPreviewControlBackend(false); });
    cancelBackendBtn_ = new PushButton(trText(QStringLiteral("取消当前查询")), lockCard);
    connect(cancelBackendBtn_, &PushButton::clicked, this, [this] { onControlBackend(false); });
    terminateBackendBtn_ = new PushButton(trText(QStringLiteral("终止会话")), lockCard);
    terminateBackendBtn_->setProperty("primary", true);
    connect(terminateBackendBtn_, &PushButton::clicked, this, [this] { onControlBackend(true); });
    killRow->addWidget(previewCancelBtn);
    killRow->addWidget(cancelBackendBtn_);
    killRow->addWidget(terminateBackendBtn_);
    lLayout->addLayout(killRow);

    pageLayout->addWidget(lockCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CnPgToolsPane::buildTablespaceAndBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Tablespace Usage
    auto *tsCard = makeCard(container);
    auto *tLayout = new QVBoxLayout(tsCard);
    tLayout->setContentsMargins(16, 16, 16, 16);
    tLayout->setSpacing(10);

    auto *tHeader = new QHBoxLayout();
    auto *tTitle = new QLabel(trText(QStringLiteral("表空间使用情况")), tsCard);
    applyRelativeFont(tTitle, 1, true);
    tHeader->addWidget(tTitle);
    tHeader->addStretch(1);
    auto *tPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), tsCard);
    connect(tPreviewBtn, &PushButton::clicked, this, [this] { onPreviewTablespacesSql(); });
    tsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新表空间")), tsCard);
    tsLoadBtn_->setProperty("primary", true);
    connect(tsLoadBtn_, &PushButton::clicked, this, [this] { onLoadTablespaces(); });
    tHeader->addWidget(tPreviewBtn);
    tHeader->addWidget(tsLoadBtn_);
    tLayout->addLayout(tHeader);

    tsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("表空间名称")), trText(QStringLiteral("所有者")),
                    trText(QStringLiteral("存储路径")), trText(QStringLiteral("大小（字节）")),
                    trText(QStringLiteral("格式化大小"))},
        QVector<int>{150, 110, 260, 120, 100},
        tsCard);
    tsTable_->setMinimumHeight(140);
    tLayout->addWidget(tsTable_);
    pageLayout->addWidget(tsCard);

    // Card 2: Logical Backup & Restore CLI Wizard (aligned 4-column grid)
    auto *cliCard = makeCard(container);
    auto *cLayout = new QVBoxLayout(cliCard);
    cLayout->setContentsMargins(16, 16, 16, 16);
    cLayout->setSpacing(12);

    const QString dumpBin = cnPgDumpBinaryName(profile_.driver);
    const QString restoreBin = cnPgRestoreBinaryName(profile_.driver);
    auto *cTitle = new QLabel(
        trText(QStringLiteral("逻辑备份与还原向导（%1 / %2）")).arg(dumpBin, restoreBin),
        cliCard);
    cTitle->setProperty("i18nSkip", true);
    applyRelativeFont(cTitle, 1, true);
    cLayout->addWidget(cTitle);

    auto *secNote = new QLabel(
        trText(QStringLiteral("安全说明：生成的命令仅使用 -W 交互提示或环境变量占位符（<PASSWORD>），不会嵌入明文密码。")),
        cliCard);
    secNote->setProperty("muted", true);
    secNote->setWordWrap(true);
    cLayout->addWidget(secNote);

    QString defaultHost = profile_.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile_.host.trimmed();
    int defaultPort = (profile_.port >= 1 && profile_.port <= 65535) ? profile_.port : 5432;
    if (defaultHost.contains(QLatin1Char(','))) {
        const auto endpoints = parseClusterEndpoints(defaultHost, defaultPort);
        if (!endpoints.isEmpty() && !endpoints.at(0).host.trimmed().isEmpty()) {
            defaultHost = endpoints.at(0).host.trimmed();
            if (endpoints.at(0).port >= 1 && endpoints.at(0).port <= 65535)
                defaultPort = endpoints.at(0).port;
        }
    }
    const QString defaultUser = profile_.user.trimmed().isEmpty() ? QStringLiteral("system") : profile_.user.trimmed();
    const QString defaultDb = profile_.database.trimmed().isEmpty() ? QStringLiteral("postgres") : profile_.database.trimmed();

    auto *grid = new QGridLayout();
    grid->setContentsMargins(0, 4, 0, 0);
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(10);
    grid->setColumnStretch(0, 0);
    grid->setColumnStretch(1, 3);
    grid->setColumnStretch(2, 0);
    grid->setColumnStretch(3, 2);

    cliHostInput_ = new TextInput(defaultHost, cliCard);
    cliHostInput_->setObjectName(QStringLiteral("cnPgCliHostInput"));
    setExpandingWidth(cliHostInput_);
    cliPortSpin_ = new NumberInput(cliCard);
    cliPortSpin_->setObjectName(QStringLiteral("cnPgCliPortSpin"));
    cliPortSpin_->setRange(1, 65535);
    cliPortSpin_->setValue(defaultPort);
    setExpandingWidth(cliPortSpin_);
    grid->addWidget(makeLeftLabel(trText(QStringLiteral("主机地址")), 72, cliCard), 0, 0);
    grid->addWidget(cliHostInput_, 0, 1);
    grid->addWidget(makeLeftLabel(trText(QStringLiteral("端口")), 56, cliCard), 0, 2);
    grid->addWidget(cliPortSpin_, 0, 3);

    cliUserInput_ = new TextInput(defaultUser, cliCard);
    setExpandingWidth(cliUserInput_);
    cliDbInput_ = new TextInput(defaultDb, cliCard);
    setExpandingWidth(cliDbInput_);
    grid->addWidget(makeLeftLabel(trText(QStringLiteral("用户名")), 72, cliCard), 1, 0);
    grid->addWidget(cliUserInput_, 1, 1);
    grid->addWidget(makeLeftLabel(trText(QStringLiteral("数据库")), 56, cliCard), 1, 2);
    grid->addWidget(cliDbInput_, 1, 3);

    cliSchemaInput_ = new TextInput(cliCard);
    cliSchemaInput_->setPlaceholderText(trText(QStringLiteral("留空表示整库")));
    setExpandingWidth(cliSchemaInput_);
    cliFormatSelect_ = new Select(cliCard);
    cliFormatSelect_->addItem(trText(QStringLiteral("自定义二进制 (-F c)")), int(CnPgDumpFormat::Custom));
    cliFormatSelect_->addItem(trText(QStringLiteral("纯文本 SQL (-F p)")), int(CnPgDumpFormat::Plain));
    cliFormatSelect_->addItem(trText(QStringLiteral("目录并发 (-F d)")), int(CnPgDumpFormat::Directory));
    setExpandingWidth(cliFormatSelect_);
    grid->addWidget(makeLeftLabel(trText(QStringLiteral("架构名称")), 72, cliCard), 2, 0);
    grid->addWidget(cliSchemaInput_, 2, 1);
    grid->addWidget(makeLeftLabel(trText(QStringLiteral("格式")), 56, cliCard), 2, 2);
    grid->addWidget(cliFormatSelect_, 2, 3);

    cliPathInput_ = new TextInput(QStringLiteral("/backup/%1.dmp").arg(defaultDb), cliCard);
    cliPathInput_->setPlaceholderText(trText(QStringLiteral("备份文件或目录路径")));
    setExpandingWidth(cliPathInput_);
    cliJobsSpin_ = new NumberInput(cliCard);
    cliJobsSpin_->setRange(1, 64);
    cliJobsSpin_->setValue(1);
    setExpandingWidth(cliJobsSpin_);
    grid->addWidget(makeLeftLabel(trText(QStringLiteral("备份路径")), 72, cliCard), 3, 0);
    grid->addWidget(cliPathInput_, 3, 1);
    grid->addWidget(makeLeftLabel(trText(QStringLiteral("并发数")), 56, cliCard), 3, 2);
    grid->addWidget(cliJobsSpin_, 3, 3);

    auto *optsRow = new QHBoxLayout();
    optsRow->setContentsMargins(0, 0, 0, 0);
    optsRow->setSpacing(16);
    cliSchemaOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅结构 (-s)")), cliCard);
    cliDataOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅数据 (-a)")), cliCard);
    cliCleanCheck_ = new CheckBox(trText(QStringLiteral("清理重建 (-c)")), cliCard);
    cliCreateDbCheck_ = new CheckBox(trText(QStringLiteral("建库 (-C)")), cliCard);
    optsRow->addWidget(cliSchemaOnlyCheck_);
    optsRow->addWidget(cliDataOnlyCheck_);
    optsRow->addWidget(cliCleanCheck_);
    optsRow->addWidget(cliCreateDbCheck_);
    optsRow->addStretch(1);
    grid->addWidget(makeLeftLabel(trText(QStringLiteral("选项")), 72, cliCard), 4, 0);
    grid->addLayout(optsRow, 4, 1, 1, 3);
    cLayout->addLayout(grid);

    auto *actions = new QHBoxLayout();
    actions->addStretch(1);
    cliCopyBtn_ = new PushButton(trText(QStringLiteral("复制最新命令")), cliCard);
    connect(cliCopyBtn_, &PushButton::clicked, this, [this] { onCopyLastCommand(); });
    cliGenRestoreBtn_ = new PushButton(trText(QStringLiteral("生成还原命令")), cliCard);
    connect(cliGenRestoreBtn_, &PushButton::clicked, this, [this] { previewRestoreCommand(); });
    cliGenDumpBtn_ = new PushButton(trText(QStringLiteral("生成备份命令")), cliCard);
    cliGenDumpBtn_->setProperty("primary", true);
    connect(cliGenDumpBtn_, &PushButton::clicked, this, [this] { previewDumpCommand(); });
    actions->addWidget(cliCopyBtn_);
    actions->addWidget(cliGenRestoreBtn_);
    actions->addWidget(cliGenDumpBtn_);
    cLayout->addLayout(actions);

    pageLayout->addWidget(cliCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CnPgToolsPane::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("cnPgConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *CnPgToolsPane::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("cnPgFooterStatus"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = new PushButton(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setObjectName(QStringLiteral("cnPgCancelBtn"));
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    if (!embeddedInTab_) {
        closeBtn_ = new PushButton(trText(QStringLiteral("关闭")), bar);
        closeBtn_->setObjectName(QStringLiteral("cnPgCloseBtn"));
        connect(closeBtn_, &PushButton::clicked, this, [this] { emit closeRequested(); });
        layout->addWidget(closeBtn_);
    }
    return bar;
}

void CnPgToolsPane::refreshThemeStyles() {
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
    if (clusterMonitorPage_) clusterMonitorPage_->refreshThemeStyles();
    if (clusterBroadcastPage_) clusterBroadcastPage_->refreshThemeStyles();
}

void CnPgToolsPane::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int CnPgToolsPane::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString CnPgToolsPane::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

QString CnPgToolsPane::headerTitleText() const {
    return headerTitleLabel_ ? headerTitleLabel_->text() : QString{};
}

QString CnPgToolsPane::headerEngineBadgeText() const {
    return engineBadge_ ? engineBadge_->text() : QString{};
}

void CnPgToolsPane::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void CnPgToolsPane::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void CnPgToolsPane::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void CnPgToolsPane::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    const bool kingbase = isKingbaseEngine(profile_.driver);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, compatLoadBtn_, paramsLoadBtn_,
        topSqlLoadBtn_, replLoadBtn_, lockLoadBtn_,
        cancelBackendBtn_, terminateBackendBtn_, tsLoadBtn_
    };
    for (PushButton *btn : actionButtons) {
        if (btn)
            btn->setEnabled(!busy);
    }
    if (wdrRefreshBtn_)
        wdrRefreshBtn_->setEnabled(!busy && !kingbase);
    if (wdrCreateBtn_)
        wdrCreateBtn_->setEnabled(!busy && !kingbase);

    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void CnPgToolsPane::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void CnPgToolsPane::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<CnPgToolsPane>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<CnPgToolsPane> self(this);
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

void CnPgToolsPane::finishWorkerWithError(const QString &error) {
    if (wdrPermBanner_ && isCnPgWdrPermissionError(error)) wdrPermBanner_->setVisible(true);
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void CnPgToolsPane::runSqlAction(const QString &taskLabel,
                                 const QString &sql,
                                 const QString &okBadge,
                                 std::function<QString(const QString &)> formatError) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge, formatError = std::move(formatError)](
                               const Cancellation &cancel, QPointer<CnPgToolsPane> self) {
        QueryResult res = executeCnPgDbaSql(prof, sql, cancel);
        if (!res.error.isEmpty() && formatError)
            res.error = formatError(res.error);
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

CnPgDumpOptions CnPgToolsPane::collectDumpOptions() const {
    CnPgDumpOptions opt;
    opt.kind = profile_.driver;
    opt.host = cliHostInput_->text().trimmed();
    opt.port = cliPortSpin_->value();
    opt.user = cliUserInput_->text().trimmed();
    opt.database = cliDbInput_->text().trimmed();
    opt.schema = cliSchemaInput_->text().trimmed();
    opt.format = static_cast<CnPgDumpFormat>(cliFormatSelect_->currentData().toInt());
    opt.outputPath = cliPathInput_->text().trimmed();
    opt.jobs = cliJobsSpin_->value();
    opt.schemaOnly = cliSchemaOnlyCheck_->isChecked();
    opt.dataOnly = cliDataOnlyCheck_->isChecked();
    opt.clean = cliCleanCheck_->isChecked();
    return opt;
}

CnPgRestoreOptions CnPgToolsPane::collectRestoreOptions() const {
    CnPgRestoreOptions opt;
    opt.kind = profile_.driver;
    opt.host = cliHostInput_->text().trimmed();
    opt.port = cliPortSpin_->value();
    opt.user = cliUserInput_->text().trimmed();
    opt.database = cliDbInput_->text().trimmed();
    opt.schema = cliSchemaInput_->text().trimmed();
    opt.format = static_cast<CnPgDumpFormat>(cliFormatSelect_->currentData().toInt());
    opt.inputPath = cliPathInput_->text().trimmed();
    opt.jobs = cliJobsSpin_->value();
    opt.clean = cliCleanCheck_->isChecked();
    opt.createDb = cliCreateDbCheck_->isChecked();
    return opt;
}

void CnPgToolsPane::previewCompatibilitySql() {
    const QString sql = buildCnPgShowCompatibilitySql(profile_.driver) +
                        QStringLiteral("\n") +
                        buildCnPgVersionAndModeSql(profile_.driver);
    appendConsole(QStringLiteral("-- Compatibility Check SQL\n") + sql);
    setStatusMessage(trText(QStringLiteral("已生成兼容模式检测 SQL 预览")));
}

void CnPgToolsPane::previewDumpCommand() {
    try {
        const QString cmd = buildCnPgDumpCommand(collectDumpOptions());
        lastGeneratedCommand_ = cmd;
        appendConsole(QStringLiteral("-- Logical Backup Command\n") + cmd);
        setStatusMessage(trText(QStringLiteral("已生成脱敏备份命令")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CnPgToolsPane::previewRestoreCommand() {
    try {
        const QString cmd = buildCnPgRestoreCommand(collectRestoreOptions());
        lastGeneratedCommand_ = cmd;
        appendConsole(QStringLiteral("-- Logical Restore Command\n") + cmd);
        setStatusMessage(trText(QStringLiteral("已生成脱敏还原命令")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CnPgToolsPane::onRefreshStatus() {
    onLoadCompatibility();
}

void CnPgToolsPane::onLoadCompatibility() {
    appendConsole(QStringLiteral("-- Compatibility Info\n") + buildCnPgVersionAndModeSql(profile_.driver));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在检测版本与兼容模式")),
                [prof](const Cancellation &cancel, QPointer<CnPgToolsPane> self) {
                    QString err;
                    const CnPgCompatibilityInfo info = fetchCnPgCompatibility(prof, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, info, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->populateCompatibilityInfo(info);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("兼容模式检测完成")));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void CnPgToolsPane::onLoadKeyParams() {
    appendConsole(QStringLiteral("-- Key GUC Params\n") + buildCnPgKeyParamsSql(profile_.driver));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在采集关键 GUC 参数")),
                [prof](const Cancellation &cancel, QPointer<CnPgToolsPane> self) {
                    QString err;
                    const auto params = fetchCnPgKeyParams(prof, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, params, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->populateParamsTable(params);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已采集 %1 项参数")).arg(int(params.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void CnPgToolsPane::onPreviewWdrSql() {
    const int limit = wdrLimitSpin_ ? wdrLimitSpin_->value() : 30;
    appendConsole(QStringLiteral("-- WDR Snapshots SQL\n") + buildCnPgWdrSnapshotListSql(profile_.driver, limit));
    if (!isKingbaseEngine(profile_.driver)) {
        appendConsole(QStringLiteral("-- Create WDR Snapshot\n") + buildCnPgCreateWdrSnapshotSql(profile_.driver));
    }
    setStatusMessage(trText(QStringLiteral("已生成 WDR SQL 预览")));
}

void CnPgToolsPane::onLoadWdrSnapshots() {
    const int limit = wdrLimitSpin_ ? wdrLimitSpin_->value() : 30;
    appendConsole(QStringLiteral("-- WDR Snapshots\n") + buildCnPgWdrSnapshotListSql(profile_.driver, limit));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取 WDR 快照列表")),
                [prof, limit](const Cancellation &cancel, QPointer<CnPgToolsPane> self) {
                    QString err;
                    const auto snaps = fetchCnPgWdrSnapshots(prof, limit, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, snaps, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        if (self->wdrPermBanner_) self->wdrPermBanner_->setVisible(false);
                        self->populateWdrTable(snaps);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已读取 %1 个 WDR 快照")).arg(int(snaps.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void CnPgToolsPane::onCreateWdrSnapshot() {
    try {
        runSqlAction(trText(QStringLiteral("正在创建 WDR 快照")),
                     buildCnPgCreateWdrSnapshotSql(profile_.driver),
                     trText(QStringLiteral("完成")),
                     formatCnPgWdrErrorMessage);
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CnPgToolsPane::onPreviewTopSql() {
    const int limit = topSqlLimitSpin_ ? topSqlLimitSpin_->value() : 50;
    const QString sortBy = topSqlSortSelect_ ? topSqlSortSelect_->currentData().toString() : QStringLiteral("total_time");
    appendConsole(QStringLiteral("-- Top SQL\n") + buildCnPgTopSql(profile_.driver, limit, sortBy));
    setStatusMessage(trText(QStringLiteral("已生成 Top SQL 预览")));
}

void CnPgToolsPane::onLoadTopSql() {
    const int limit = topSqlLimitSpin_ ? topSqlLimitSpin_->value() : 50;
    const QString sortBy = topSqlSortSelect_ ? topSqlSortSelect_->currentData().toString() : QStringLiteral("total_time");
    appendConsole(QStringLiteral("-- Top SQL\n") + buildCnPgTopSql(profile_.driver, limit, sortBy));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取 Top SQL")),
                [prof, limit, sortBy](const Cancellation &cancel, QPointer<CnPgToolsPane> self) {
                    QString err;
                    const auto entries = fetchCnPgTopSql(prof, limit, sortBy, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, entries, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->populateTopSqlTable(entries);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已加载 %1 条 SQL 诊断记录")).arg(int(entries.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void CnPgToolsPane::onPreviewReplicationSql() {
    appendConsole(QStringLiteral("-- Replication Status SQL\n") + buildCnPgReplicationStatusSql(profile_.driver));
    setStatusMessage(trText(QStringLiteral("已生成复制状态 SQL 预览")));
}

void CnPgToolsPane::onLoadReplication() {
    appendConsole(QStringLiteral("-- Replication Status\n") + buildCnPgReplicationStatusSql(profile_.driver));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取主备流复制状态")),
                [prof](const Cancellation &cancel, QPointer<CnPgToolsPane> self) {
                    QString err;
                    const auto rows = fetchCnPgReplication(prof, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->populateReplicationTable(rows);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已读取 %1 条复制通道")).arg(int(rows.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void CnPgToolsPane::onPreviewLockWaitSql() {
    appendConsole(QStringLiteral("-- Lock Wait Chain SQL\n") + buildCnPgLockWaitChainSql(profile_.driver));
    setStatusMessage(trText(QStringLiteral("已生成锁等待链 SQL 预览")));
}

void CnPgToolsPane::onLoadLockWaits() {
    appendConsole(QStringLiteral("-- Lock Wait Chain\n") + buildCnPgLockWaitChainSql(profile_.driver));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在扫描锁等待链")),
                [prof](const Cancellation &cancel, QPointer<CnPgToolsPane> self) {
                    QString err;
                    const auto rows = fetchCnPgLockWaits(prof, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->lockEntries_ = rows;
                        self->populateLockWaitsTable(rows);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("发现 %1 条锁等待记录")).arg(int(rows.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void CnPgToolsPane::onPreviewControlBackend(bool terminate) {
    const qint64 pid = targetPidSpin_ ? targetPidSpin_->value() : 0;
    try {
        const QString sql = terminate
                                ? buildCnPgTerminateBackendSql(profile_.driver, pid)
                                : buildCnPgCancelBackendSql(profile_.driver, pid);
        appendConsole(QStringLiteral("-- Session Control Preview\n") + sql);
        setStatusMessage(trText(QStringLiteral("已生成会话控制 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CnPgToolsPane::onControlBackend(bool terminate) {
    const qint64 pid = targetPidSpin_ ? targetPidSpin_->value() : 0;
    try {
        const QString sql = terminate
                                ? buildCnPgTerminateBackendSql(profile_.driver, pid)
                                : buildCnPgCancelBackendSql(profile_.driver, pid);
        runSqlAction(terminate ? trText(QStringLiteral("正在终止目标会话")) : trText(QStringLiteral("正在取消目标查询")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CnPgToolsPane::onPreviewTablespacesSql() {
    appendConsole(QStringLiteral("-- Tablespaces SQL\n") + buildCnPgTablespacesSql(profile_.driver));
    setStatusMessage(trText(QStringLiteral("已生成表空间查询 SQL 预览")));
}

void CnPgToolsPane::onLoadTablespaces() {
    appendConsole(QStringLiteral("-- Tablespaces\n") + buildCnPgTablespacesSql(profile_.driver));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取表空间使用情况")),
                [prof](const Cancellation &cancel, QPointer<CnPgToolsPane> self) {
                    QString err;
                    const auto rows = fetchCnPgTablespaces(prof, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->populateTablespacesTable(rows);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已读取 %1 个表空间")).arg(int(rows.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void CnPgToolsPane::onCopyLastCommand() {
    if (lastGeneratedCommand_.isEmpty()) {
        setStatusMessage(trText(QStringLiteral("请先生成备份或还原命令")), QStringLiteral("warning"));
        return;
    }
    if (auto *cb = QApplication::clipboard())
        cb->setText(lastGeneratedCommand_);
    setStatusMessage(trText(QStringLiteral("已复制最新命令到剪贴板")));
}

void CnPgToolsPane::populateCompatibilityInfo(const CnPgCompatibilityInfo &info) {
    if (compatVersionVal_)
        compatVersionVal_->setText(info.version.isEmpty() ? QStringLiteral("-") : info.version);
    if (compatDbVal_)
        compatDbVal_->setText(info.currentDatabase.isEmpty() ? QStringLiteral("-") : info.currentDatabase);
    if (compatModeVal_)
        compatModeVal_->setText(info.compatibilityMode.isEmpty() ? QStringLiteral("-") : info.compatibilityMode);
    if (compatEncodingVal_)
        compatEncodingVal_->setText(info.encoding.isEmpty() ? QStringLiteral("-") : info.encoding);
    if (compatSourceVal_ && !info.modeSource.isEmpty())
        compatSourceVal_->setText(info.modeSource);
}

void CnPgToolsPane::populateParamsTable(const QVector<CnPgParamEntry> &entries) {
    paramsTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        paramsTable_->setItem(r, 0, makeTextItem(e.name));
        paramsTable_->setItem(r, 1, makeTextItem(e.setting));
        paramsTable_->setItem(r, 2, makeTextItem(e.unit, Qt::AlignCenter));
        paramsTable_->setItem(r, 3, makeTextItem(e.source));
        paramsTable_->setItem(r, 4, makeTextItem(healthBadgeText(e.healthLevel), Qt::AlignCenter));
        paramsTable_->setItem(r, 5, makeTextItem(e.healthHint));
    }
    autoFitTableColumns(paramsTable_);
}

void CnPgToolsPane::populateWdrTable(const QVector<CnPgWdrSnapshot> &snapshots) {
    wdrTable_->setRowCount(int(snapshots.size()));
    for (int r = 0; r < int(snapshots.size()); ++r) {
        const auto &s = snapshots.at(r);
        wdrTable_->setItem(r, 0, makeTextItem(QString::number(s.snapshotId), Qt::AlignRight | Qt::AlignVCenter));
        wdrTable_->setItem(r, 1, makeTextItem(s.startTime));
        wdrTable_->setItem(r, 2, makeTextItem(s.endTime));
        wdrTable_->setItem(r, 3, makeTextItem(s.status, Qt::AlignCenter));
    }
    autoFitTableColumns(wdrTable_);
}

void CnPgToolsPane::populateTopSqlTable(const QVector<CnPgTopSqlEntry> &entries) {
    topSqlTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        topSqlTable_->setItem(r, 0, makeTextItem(e.uniqueSqlId));
        topSqlTable_->setItem(r, 1, makeTextItem(QString::number(e.calls), Qt::AlignRight | Qt::AlignVCenter));
        topSqlTable_->setItem(r, 2, makeTextItem(QString::number(e.totalTimeMs, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        topSqlTable_->setItem(r, 3, makeTextItem(QString::number(e.avgTimeMs, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        topSqlTable_->setItem(r, 4, makeTextItem(QString::number(e.rows), Qt::AlignRight | Qt::AlignVCenter));
        topSqlTable_->setItem(r, 5, makeTextItem(e.userName));
        topSqlTable_->setItem(r, 6, makeTextItem(e.dbName));
        topSqlTable_->setItem(r, 7, makeTextItem(e.queryText.simplified().left(160)));
    }
    autoFitTableColumns(topSqlTable_);
}

void CnPgToolsPane::populateReplicationTable(const QVector<CnPgReplicationEntry> &entries) {
    replTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        replTable_->setItem(r, 0, makeTextItem(QString::number(e.pid), Qt::AlignRight | Qt::AlignVCenter));
        replTable_->setItem(r, 1, makeTextItem(e.applicationName));
        replTable_->setItem(r, 2, makeTextItem(e.clientAddr));
        replTable_->setItem(r, 3, makeTextItem(e.state, Qt::AlignCenter));
        replTable_->setItem(r, 4, makeTextItem(e.syncState, Qt::AlignCenter));
        replTable_->setItem(r, 5, makeTextItem(e.replayLag, Qt::AlignRight | Qt::AlignVCenter));
        replTable_->setItem(r, 6, makeTextItem(e.writeLag, Qt::AlignRight | Qt::AlignVCenter));
        replTable_->setItem(r, 7, makeTextItem(e.flushLag, Qt::AlignRight | Qt::AlignVCenter));
        replTable_->setItem(r, 8, makeTextItem(e.sentLsn));
        replTable_->setItem(r, 9, makeTextItem(e.replayLsn));
    }
    autoFitTableColumns(replTable_);
}

void CnPgToolsPane::populateLockWaitsTable(const QVector<CnPgLockWaitEntry> &entries) {
    lockTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        lockTable_->setItem(r, 0, makeTextItem(QString::number(e.blockedPid), Qt::AlignRight | Qt::AlignVCenter));
        lockTable_->setItem(r, 1, makeTextItem(e.blockedUser));
        lockTable_->setItem(r, 2, makeTextItem(e.blockedQuery.simplified().left(140)));
        lockTable_->setItem(r, 3, makeTextItem(QString::number(e.blockingPid), Qt::AlignRight | Qt::AlignVCenter));
        lockTable_->setItem(r, 4, makeTextItem(e.blockingUser));
        lockTable_->setItem(r, 5, makeTextItem(e.blockingQuery.simplified().left(140)));
        lockTable_->setItem(r, 6, makeTextItem(e.waitEvent));
        lockTable_->setItem(r, 7, makeTextItem(e.lockMode, Qt::AlignCenter));
        lockTable_->setItem(r, 8, makeTextItem(e.relationName));
    }
    autoFitTableColumns(lockTable_);
}

void CnPgToolsPane::populateTablespacesTable(const QVector<CnPgTablespaceInfo> &entries) {
    tsTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &t = entries.at(r);
        tsTable_->setItem(r, 0, makeTextItem(t.name));
        tsTable_->setItem(r, 1, makeTextItem(t.owner));
        tsTable_->setItem(r, 2, makeTextItem(t.location));
        tsTable_->setItem(r, 3, makeTextItem(QString::number(t.sizeBytes), Qt::AlignRight | Qt::AlignVCenter));
        tsTable_->setItem(r, 4, makeTextItem(t.sizePretty, Qt::AlignRight | Qt::AlignVCenter));
    }
    autoFitTableColumns(tsTable_);
}

void openCnPgToolsPane(MainWindow *window, const ConnectionProfile &profile, int initialPage) {
    if (!window || !window->tabs_)
        return;
    const QString targetKey = !profile.id.trimmed().isEmpty()
        ? profile.id.trimmed()
        : QStringLiteral("%1|%2|%3|%4")
              .arg(databaseKindKey(profile.driver), profile.host.trimmed())
              .arg(profile.port)
              .arg(profile.database.trimmed());

    for (int i = 0; i < window->tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<CnPgToolsPane *>(window->tabs_->widget(i))) {
            if (existing->driver() == profile.driver && existing->connectionKey() == targetKey) {
                if (initialPage >= 0)
                    existing->switchToPage(initialPage);
                window->tabs_->setCurrentIndex(i);
                return;
            }
        }
    }

    auto *pane = new CnPgToolsPane(profile, true, window);
    if (initialPage >= 0)
        pane->switchToPage(initialPage);
    const QString engineName = cnPgEngineDisplayName(profile.driver);
    const QString connName = profile.name.trimmed().isEmpty()
        ? (profile.host.trimmed().isEmpty() ? engineName : profile.host.trimmed())
        : profile.name.trimmed();
    const QString title = connName.contains(engineName, Qt::CaseInsensitive)
        ? trText(QStringLiteral("%1 · DBA 工具箱")).arg(connName)
        : trText(QStringLiteral("%1 · %2 DBA 工具箱")).arg(connName, engineName);
    const int idx = window->addWorkspaceTab(pane, title, databaseIcon(profile.driver));
    window->tabs_->setCurrentIndex(idx);
}

} // namespace quesail::ui
