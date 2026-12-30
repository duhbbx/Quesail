// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "oceanbase_tools_dialog.hpp"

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
#include <QMessageBox>
#include <QMetaObject>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>
#include <memory>
#include <stdexcept>

namespace quesail::ui {
namespace {

QString formatConnectionSubtitle(const ConnectionProfile &profile, OceanBaseMode mode) {
    QStringList parts;
    if (!profile.name.trimmed().isEmpty())
        parts.append(profile.name.trimmed());
    QString endpoint = profile.host.trimmed();
    if (!endpoint.isEmpty() && profile.port > 0)
        endpoint += QStringLiteral(":%1").arg(profile.port);
    if (!profile.database.trimmed().isEmpty()) {
        endpoint = endpoint.isEmpty()
                       ? profile.database.trimmed()
                       : QStringLiteral("%1/%2").arg(endpoint, profile.database.trimmed());
    }
    if (!endpoint.isEmpty())
        parts.append(endpoint);
    if (!profile.user.trimmed().isEmpty())
        parts.append(profile.user.trimmed());
    parts.append(oceanBaseViewPrefix(mode) + QStringLiteral(".*"));
    return parts.join(QStringLiteral("  ·  "));
}

QString formatBytes(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0)
        return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    return QStringLiteral("%1 GB").arg(QString::number(mb / 1024.0, 'f', 2));
}

QTableWidgetItem *makeTextItem(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    return item;
}

QTableWidgetItem *makeNumericItem(qint64 value) {
    auto *item = new QTableWidgetItem(QString::number(value));
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    return item;
}

QTableWidgetItem *makeDoubleItem(double value, int decimals = 2) {
    auto *item = new QTableWidgetItem(QString::number(value, 'f', decimals));
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    return item;
}

QWidget *wrapScrollPage(QWidget *parent, QWidget **contentOut, QVBoxLayout **layoutOut) {
    auto *scroll = new QScrollArea(parent);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto *container = new QWidget(scroll);
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(2, 2, 8, 8);
    layout->setSpacing(12);
    scroll->setWidget(container);

    *contentOut = container;
    *layoutOut = layout;
    return scroll;
}

QString formatServerEndpoint(const QString &ip, int port) {
    if (ip.isEmpty())
        return {};
    return port > 0 ? QStringLiteral("%1:%2").arg(ip).arg(port) : ip;
}

} // namespace

OceanBaseToolsDialog::OceanBaseToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile), mode_(oceanBaseModeFor(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("oceanbaseToolsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("OceanBase 分布式运维工具")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    quesail::ui::applyTheme(this);
    refreshThemeStyles();

    QPointer<OceanBaseToolsDialog> self(this);
    quesail::ui::bindThemeRefresh(this, [self] {
        if (self)
            self->refreshThemeStyles();
    });
}

OceanBaseToolsDialog::~OceanBaseToolsDialog() {
    cancelActiveTask();
    if (activeThread_) {
        activeThread_->wait(2000);
        if (activeThread_->isFinished()) {
            delete activeThread_;
            activeThread_ = nullptr;
        }
    }
}

void OceanBaseToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(12);

    root->addWidget(buildHeaderBanner(this));

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    auto *topPane = new QWidget(splitter);
    auto *topLayout = new QHBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(12);

    sidebar_ = new CategoryList(topPane);
    sidebar_->setObjectName(QStringLiteral("oceanbaseSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        quesail::trText(QStringLiteral("租户与资源单元")),
        quesail::trText(QStringLiteral("合并与转储")),
        quesail::trText(QStringLiteral("分区与 Leader 分布")),
        quesail::trText(QStringLiteral("SQL 审计与慢查询"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("oceanbasePages"));
    pages_->addWidget(buildTenantsAndUnitsPage(pages_));
    pages_->addWidget(buildCompactionPage(pages_));
    pages_->addWidget(buildLocationsPage(pages_));
    pages_->addWidget(buildSqlAuditPage(pages_));
    topLayout->addWidget(pages_, 1);
    attachClusterPagesToDbaDialog(sidebar_, pages_, profile_, [this](const QString &msg) { appendLog(msg); });

    connect(sidebar_, &QListWidget::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    sidebar_->setCurrentRow(0);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard(splitter));
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{500, 140});

    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar(this));
}

QWidget *OceanBaseToolsDialog::buildHeaderBanner(QWidget *parent) {
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("oceanbaseHeaderCard"));
    quesail::ui::styleCardPanel(card);
    cards_.append(card);

    auto *layout = new QHBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);

    auto *iconLabel = new QLabel(card);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setScaledContents(true);
    iconLabel->setPixmap(quesail::ui::databaseIcon(profile_.driver).pixmap(28, 28));
    layout->addWidget(iconLabel, 0, Qt::AlignVCenter);

    auto *titleCol = new QVBoxLayout();
    titleCol->setSpacing(2);

    auto *title = new QLabel(quesail::trText(QStringLiteral("OceanBase 分布式运维工作台")), card);
    quesail::ui::applyRelativeFont(title, 3, true);
    titleCol->addWidget(title);

    auto *subtitle = new QLabel(formatConnectionSubtitle(profile_, mode_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    quesail::ui::applyRelativeFont(subtitle, -1, false);
    titleCol->addWidget(subtitle);

    layout->addLayout(titleCol, 1);

    modeBadge_ = quesail::ui::makeBadgeLabel(
        oceanBaseModeDisplayName(mode_),
        mode_ == OceanBaseMode::Oracle ? QStringLiteral("warning") : QStringLiteral("info"),
        card);
    modeBadge_->setObjectName(QStringLiteral("oceanbaseModeBadge"));
    layout->addWidget(modeBadge_, 0, Qt::AlignVCenter);

    statusBadge_ = quesail::ui::makeBadgeLabel(
        quesail::trText(QStringLiteral("未检测")),
        QStringLiteral("default"),
        card);
    statusBadge_->setObjectName(QStringLiteral("oceanbaseStatusBadge"));
    layout->addWidget(statusBadge_, 0, Qt::AlignVCenter);

    refreshStatusBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("oceanbaseRefreshStatusBtn"));
    connect(refreshStatusBtn_, &QPushButton::clicked, this, [this] { refreshStatusOverview(); });
    layout->addWidget(refreshStatusBtn_, 0, Qt::AlignVCenter);

    return card;
}

QFrame *OceanBaseToolsDialog::createCard(QWidget *parent,
                                         const QString &title,
                                         const QString &subtitle) {
    auto *card = new QFrame(parent);
    quesail::ui::styleCardPanel(card);
    cards_.append(card);

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(12);

    if (!title.isEmpty()) {
        auto *headerCol = new QVBoxLayout();
        headerCol->setSpacing(2);
        auto *titleLabel = new QLabel(title, card);
        quesail::ui::applyRelativeFont(titleLabel, 1, true);
        headerCol->addWidget(titleLabel);
        if (!subtitle.isEmpty()) {
            auto *subLabel = new QLabel(subtitle, card);
            subLabel->setProperty("muted", true);
            quesail::ui::applyRelativeFont(subLabel, -1, false);
            headerCol->addWidget(subLabel);
        }
        layout->addLayout(headerCol);
    }

    return card;
}

QTableWidget *OceanBaseToolsDialog::createStyledTable(QWidget *parent,
                                                      const QStringList &headers,
                                                      const QVector<int> &widths) {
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
        table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

// ---------------------------------------------------------------------------
// Page 0: Tenants & Resource Units
// ---------------------------------------------------------------------------

QWidget *OceanBaseToolsDialog::buildTenantsAndUnitsPage(QWidget *parent) {
    QWidget *container = nullptr;
    QVBoxLayout *page = nullptr;
    QWidget *scroll = wrapScrollPage(parent, &container, &page);

    auto *tenantCard = createCard(
        container,
        quesail::trText(QStringLiteral("租户清单 (DBA_OB_TENANTS)")),
        quesail::trText(QStringLiteral("查看当前模式对应的租户 ID、类型、兼容模式、主 Zone 与 Locality 分布")));
    auto *tenantLayout = qobject_cast<QVBoxLayout *>(tenantCard->layout());

    auto *tenantToolbar = new QHBoxLayout();
    tenantToolbar->addStretch(1);
    auto *refreshTenantsBtn = new PushButton(quesail::trText(QStringLiteral("刷新租户与资源")), tenantCard);
    refreshTenantsBtn->setObjectName(QStringLiteral("oceanbaseRefreshTenantsBtn"));
    refreshTenantsBtn->setProperty("primary", true);
    connect(refreshTenantsBtn, &QPushButton::clicked, this, [this] { refreshTenantsAndResources(); });
    tenantToolbar->addWidget(refreshTenantsBtn);
    tenantLayout->addLayout(tenantToolbar);

    tenantTable_ = createStyledTable(
        tenantCard,
        QStringList{
            quesail::trText(QStringLiteral("租户 ID")),
            quesail::trText(QStringLiteral("租户名称")),
            quesail::trText(QStringLiteral("类型")),
            quesail::trText(QStringLiteral("兼容模式")),
            quesail::trText(QStringLiteral("状态")),
            QStringLiteral("PRIMARY_ZONE"),
            QStringLiteral("LOCALITY")
        },
        QVector<int>{78, 130, 82, 86, 82, 130, 180});
    tenantTable_->setObjectName(QStringLiteral("oceanbaseTenantTable"));
    tenantTable_->setMinimumHeight(140);
    connect(tenantTable_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) {
                if (row >= 0 && row < int(tenants_.size()) && freezeTenantNameInput_) {
                    freezeTenantNameInput_->setText(tenants_.at(row).tenantName);
                }
            });
    tenantLayout->addWidget(tenantTable_);
    page->addWidget(tenantCard);

    auto *poolCard = createCard(
        container,
        quesail::trText(QStringLiteral("资源池 (DBA_OB_RESOURCE_POOLS)")),
        quesail::trText(QStringLiteral("租户绑定的资源池、规格 ID、Unit 数量与副本类型")));
    auto *poolLayout = qobject_cast<QVBoxLayout *>(poolCard->layout());
    poolTable_ = createStyledTable(
        poolCard,
        QStringList{
            quesail::trText(QStringLiteral("资源池 ID")),
            quesail::trText(QStringLiteral("名称")),
            quesail::trText(QStringLiteral("规格 ID")),
            quesail::trText(QStringLiteral("Unit 数")),
            QStringLiteral("ZONE_LIST"),
            quesail::trText(QStringLiteral("租户 ID")),
            quesail::trText(QStringLiteral("副本类型"))
        },
        QVector<int>{82, 140, 76, 72, 140, 78, 96});
    poolTable_->setObjectName(QStringLiteral("oceanbasePoolTable"));
    poolTable_->setMinimumHeight(120);
    poolLayout->addWidget(poolTable_);
    page->addWidget(poolCard);

    auto *cfgCard = createCard(
        container,
        quesail::trText(QStringLiteral("资源规格 (DBA_OB_UNIT_CONFIGS)")),
        quesail::trText(QStringLiteral("各 Unit 规格的 CPU 上下限、内存容量、日志盘容量与 IOPS")));
    auto *cfgLayout = qobject_cast<QVBoxLayout *>(cfgCard->layout());
    unitConfigTable_ = createStyledTable(
        cfgCard,
        QStringList{
            quesail::trText(QStringLiteral("规格 ID")),
            quesail::trText(QStringLiteral("名称")),
            QStringLiteral("MAX_CPU"),
            QStringLiteral("MIN_CPU"),
            quesail::trText(QStringLiteral("内存")),
            quesail::trText(QStringLiteral("日志盘")),
            QStringLiteral("MAX_IOPS"),
            QStringLiteral("MIN_IOPS")
        },
        QVector<int>{74, 140, 76, 76, 98, 98, 86, 86});
    unitConfigTable_->setObjectName(QStringLiteral("oceanbaseUnitConfigTable"));
    unitConfigTable_->setMinimumHeight(120);
    cfgLayout->addWidget(unitConfigTable_);
    page->addWidget(cfgCard);

    auto *unitCard = createCard(
        container,
        quesail::trText(QStringLiteral("资源单元实例 (DBA_OB_UNITS)")),
        quesail::trText(QStringLiteral("查看各资源单元所在的 OBServer IP、端口、Zone 及迁移状态")));
    auto *unitLayout = qobject_cast<QVBoxLayout *>(unitCard->layout());
    unitTable_ = createStyledTable(
        unitCard,
        QStringList{
            QStringLiteral("UNIT_ID"),
            quesail::trText(QStringLiteral("资源池 ID")),
            QStringLiteral("ZONE"),
            QStringLiteral("SVR_IP"),
            QStringLiteral("SVR_PORT"),
            quesail::trText(QStringLiteral("状态")),
            quesail::trText(QStringLiteral("迁出节点")),
            quesail::trText(QStringLiteral("手动迁移"))
        },
        QVector<int>{76, 82, 92, 128, 80, 82, 120, 78});
    unitTable_->setObjectName(QStringLiteral("oceanbaseUnitTable"));
    unitTable_->setMinimumHeight(130);
    unitLayout->addWidget(unitTable_);
    page->addWidget(unitCard);

    page->addStretch(1);
    return scroll;
}

// ---------------------------------------------------------------------------
// Page 1: Major Compaction & Minor Freeze
// ---------------------------------------------------------------------------

QWidget *OceanBaseToolsDialog::buildCompactionPage(QWidget *parent) {
    QWidget *container = nullptr;
    QVBoxLayout *page = nullptr;
    QWidget *scroll = wrapScrollPage(parent, &container, &page);

    auto *actionCard = createCard(
        container,
        quesail::trText(QStringLiteral("合并与转储指令")),
        quesail::trText(QStringLiteral("预览或执行全局/租户级 Major Freeze、Minor Freeze 与 RootTable 清理")));
    auto *actionLayout = qobject_cast<QVBoxLayout *>(actionCard->layout());

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    freezeTenantNameInput_ = new TextInput(actionCard);
    freezeTenantNameInput_->setObjectName(QStringLiteral("oceanbaseFreezeTenantInput"));
    freezeTenantNameInput_->setPlaceholderText(quesail::trText(QStringLiteral("例如：ob_tenant_app")));
    form->addRow(quesail::trText(QStringLiteral("指定租户名称")), freezeTenantNameInput_);
    actionLayout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);

    auto *previewBtn = new PushButton(quesail::trText(QStringLiteral("预览合并 SQL")), actionCard);
    previewBtn->setObjectName(QStringLiteral("oceanbasePreviewFreezeBtn"));
    connect(previewBtn, &QPushButton::clicked, this, [this] {
        const QString tenant = freezeTenantNameInput_->text().trimmed();
        previewFreezeSql(tenant.isEmpty() ? OceanBaseFreezeAction::MajorFreeze
                                          : OceanBaseFreezeAction::MajorFreezeTenant);
    });
    btnRow->addWidget(previewBtn);

    auto *majorBtn = new PushButton(quesail::trText(QStringLiteral("全局 Major Freeze")), actionCard);
    majorBtn->setObjectName(QStringLiteral("oceanbaseMajorFreezeBtn"));
    majorBtn->setProperty("primary", true);
    connect(majorBtn, &QPushButton::clicked, this, [this] {
        executeFreezeAction(OceanBaseFreezeAction::MajorFreeze);
    });
    btnRow->addWidget(majorBtn);

    auto *minorBtn = new PushButton(quesail::trText(QStringLiteral("全局 Minor Freeze")), actionCard);
    minorBtn->setObjectName(QStringLiteral("oceanbaseMinorFreezeBtn"));
    connect(minorBtn, &QPushButton::clicked, this, [this] {
        executeFreezeAction(OceanBaseFreezeAction::MinorFreeze);
    });
    btnRow->addWidget(minorBtn);

    auto *tenantFreezeBtn = new PushButton(quesail::trText(QStringLiteral("租户 Major Freeze")), actionCard);
    tenantFreezeBtn->setObjectName(QStringLiteral("oceanbaseTenantFreezeBtn"));
    connect(tenantFreezeBtn, &QPushButton::clicked, this, [this] {
        executeFreezeAction(OceanBaseFreezeAction::MajorFreezeTenant);
    });
    btnRow->addWidget(tenantFreezeBtn);

    auto *clearRootBtn = new PushButton(quesail::trText(QStringLiteral("清理 RootTables")), actionCard);
    clearRootBtn->setObjectName(QStringLiteral("oceanbaseClearRootTablesBtn"));
    connect(clearRootBtn, &QPushButton::clicked, this, [this] {
        executeFreezeAction(OceanBaseFreezeAction::ClearRootTables);
    });
    btnRow->addWidget(clearRootBtn);

    btnRow->addStretch(1);
    actionLayout->addLayout(btnRow);
    page->addWidget(actionCard);

    auto *statusCard = createCard(
        container,
        quesail::trText(QStringLiteral("全局合并状态 (DBA_OB_MAJOR_COMPACTION)")),
        quesail::trText(QStringLiteral("查看 FROZEN_SCN、GLOBAL_BROADCAST_SCN、合并状态及异常信息")));
    auto *statusLayout = qobject_cast<QVBoxLayout *>(statusCard->layout());

    auto *refreshRow = new QHBoxLayout();
    progressTenantIdInput_ = new TextInput(statusCard);
    progressTenantIdInput_->setObjectName(QStringLiteral("oceanbaseProgressTenantIdInput"));
    progressTenantIdInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选：按租户 ID 过滤进度")));
    progressTenantIdInput_->setMaximumWidth(220);
    refreshRow->addWidget(progressTenantIdInput_);
    refreshRow->addStretch(1);

    auto *refreshBtn = new PushButton(quesail::trText(QStringLiteral("刷新合并状态")), statusCard);
    refreshBtn->setObjectName(QStringLiteral("oceanbaseRefreshCompactionBtn"));
    connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshCompactionInfo(); });
    refreshRow->addWidget(refreshBtn);
    statusLayout->addLayout(refreshRow);

    compactionTable_ = createStyledTable(
        statusCard,
        QStringList{
            QStringLiteral("FROZEN_SCN"),
            QStringLiteral("BROADCAST_SCN"),
            quesail::trText(QStringLiteral("状态")),
            quesail::trText(QStringLiteral("开始时间")),
            quesail::trText(QStringLiteral("最近完成时间")),
            quesail::trText(QStringLiteral("错误信息"))
        },
        QVector<int>{130, 130, 96, 150, 150, 140});
    compactionTable_->setObjectName(QStringLiteral("oceanbaseCompactionTable"));
    compactionTable_->setMinimumHeight(100);
    statusLayout->addWidget(compactionTable_);
    page->addWidget(statusCard);

    auto *progCard = createCard(
        container,
        quesail::trText(QStringLiteral("Tablet 合并进度 (GV$OB_TABLET_COMPACTION_PROGRESS)")),
        quesail::trText(QStringLiteral("跟踪各日志流与节点的未完成 Tablet 数量和实时进度")));
    auto *progLayout = qobject_cast<QVBoxLayout *>(progCard->layout());
    progressTable_ = createStyledTable(
        progCard,
        QStringList{
            QStringLiteral("SVR_IP"),
            QStringLiteral("PORT"),
            quesail::trText(QStringLiteral("租户 ID")),
            QStringLiteral("LS_ID"),
            quesail::trText(QStringLiteral("类型")),
            QStringLiteral("SCN"),
            quesail::trText(QStringLiteral("状态")),
            quesail::trText(QStringLiteral("总 Tablet")),
            quesail::trText(QStringLiteral("未完成")),
            quesail::trText(QStringLiteral("进度")),
            quesail::trText(QStringLiteral("开始时间"))
        },
        QVector<int>{116, 62, 68, 66, 86, 118, 80, 76, 66, 76, 140});
    progressTable_->setObjectName(QStringLiteral("oceanbaseProgressTable"));
    progressTable_->setMinimumHeight(170);
    progLayout->addWidget(progressTable_);
    page->addWidget(progCard);

    page->addStretch(1);
    return scroll;
}

// ---------------------------------------------------------------------------
// Page 2: Partitions & Leader Distribution
// ---------------------------------------------------------------------------

QWidget *OceanBaseToolsDialog::buildLocationsPage(QWidget *parent) {
    QWidget *container = nullptr;
    QVBoxLayout *page = nullptr;
    QWidget *scroll = wrapScrollPage(parent, &container, &page);

    auto *filterCard = createCard(
        container,
        quesail::trText(QStringLiteral("分区分布查询条件")),
        quesail::trText(QStringLiteral("查询 DBA_OB_TABLE_LOCATIONS 检查副本、Leader 与磁盘空间分布")));
    auto *filterLayout = qobject_cast<QVBoxLayout *>(filterCard->layout());

    auto *row = new QHBoxLayout();
    row->setSpacing(10);

    locDbInput_ = new TextInput(filterCard);
    locDbInput_->setObjectName(QStringLiteral("oceanbaseLocDbInput"));
    locDbInput_->setPlaceholderText(quesail::trText(QStringLiteral("数据库/Schema（可选）")));
    row->addWidget(locDbInput_, 1);

    locTableInput_ = new TextInput(filterCard);
    locTableInput_->setObjectName(QStringLiteral("oceanbaseLocTableInput"));
    locTableInput_->setPlaceholderText(quesail::trText(QStringLiteral("表名（可选）")));
    row->addWidget(locTableInput_, 1);

    locLimitSpin_ = new NumberInput(filterCard);
    locLimitSpin_->setObjectName(QStringLiteral("oceanbaseLocLimitSpin"));
    locLimitSpin_->setRange(10, 500);
    locLimitSpin_->setValue(200);
    locLimitSpin_->setPrefix(quesail::trText(QStringLiteral("上限 ")));
    row->addWidget(locLimitSpin_);

    auto *previewBtn = new PushButton(quesail::trText(QStringLiteral("预览 SQL")), filterCard);
    previewBtn->setObjectName(QStringLiteral("oceanbaseLocPreviewBtn"));
    connect(previewBtn, &QPushButton::clicked, this, [this] { previewTableLocationsSql(); });
    row->addWidget(previewBtn);

    auto *loadBtn = new PushButton(quesail::trText(QStringLiteral("查询分布")), filterCard);
    loadBtn->setObjectName(QStringLiteral("oceanbaseLocLoadBtn"));
    loadBtn->setProperty("primary", true);
    connect(loadBtn, &QPushButton::clicked, this, [this] { refreshTableLocations(); });
    row->addWidget(loadBtn);

    filterLayout->addLayout(row);

    locSummaryLabel_ = new QLabel(
        quesail::trText(QStringLiteral("尚未查询分区分布，点击“查询分布”获取 Leader 汇总统计")),
        filterCard);
    locSummaryLabel_->setObjectName(QStringLiteral("oceanbaseLocSummaryLabel"));
    locSummaryLabel_->setProperty("i18nSkip", true);
    locSummaryLabel_->setProperty("muted", true);
    locSummaryLabel_->setWordWrap(true);
    filterLayout->addWidget(locSummaryLabel_);

    page->addWidget(filterCard);

    auto *tableCard = createCard(
        container,
        quesail::trText(QStringLiteral("表分区与副本位置 (DBA_OB_TABLE_LOCATIONS)")),
        quesail::trText(QStringLiteral("展示分区名、角色 (LEADER/FOLLOWER)、节点地址、Zone、LS_ID 及占用空间")));
    auto *tableLayout = qobject_cast<QVBoxLayout *>(tableCard->layout());

    locTable_ = createStyledTable(
        tableCard,
        QStringList{
            quesail::trText(QStringLiteral("库/Schema")),
            quesail::trText(QStringLiteral("表名")),
            quesail::trText(QStringLiteral("类型")),
            quesail::trText(QStringLiteral("分区名")),
            quesail::trText(QStringLiteral("角色")),
            QStringLiteral("SVR_IP:PORT"),
            QStringLiteral("ZONE"),
            QStringLiteral("LS_ID"),
            quesail::trText(QStringLiteral("数据大小")),
            quesail::trText(QStringLiteral("占用空间"))
        },
        QVector<int>{106, 128, 78, 96, 82, 138, 86, 68, 92, 92});
    locTable_->setObjectName(QStringLiteral("oceanbaseLocTable"));
    locTable_->setMinimumHeight(250);
    tableLayout->addWidget(locTable_);
    page->addWidget(tableCard);

    page->addStretch(1);
    return scroll;
}

// ---------------------------------------------------------------------------
// Page 3: SQL Audit & Slow Queries
// ---------------------------------------------------------------------------

QWidget *OceanBaseToolsDialog::buildSqlAuditPage(QWidget *parent) {
    QWidget *container = nullptr;
    QVBoxLayout *page = nullptr;
    QWidget *scroll = wrapScrollPage(parent, &container, &page);

    auto *filterCard = createCard(
        container,
        quesail::trText(QStringLiteral("SQL 审计与慢查询筛选")),
        quesail::trText(QStringLiteral("查询 GV$OB_SQL_AUDIT 并换算微秒指标为毫秒，支持过滤内部 SQL 与报错语句")));
    auto *filterLayout = qobject_cast<QVBoxLayout *>(filterCard->layout());

    auto *row1 = new QHBoxLayout();
    row1->setSpacing(10);

    auditSortSelect_ = new Select(filterCard);
    auditSortSelect_->setObjectName(QStringLiteral("oceanbaseAuditSortSelect"));
    auditSortSelect_->addItem(quesail::trText(QStringLiteral("按总耗时 (elapsed_time)")), QStringLiteral("elapsed"));
    auditSortSelect_->addItem(quesail::trText(QStringLiteral("按执行耗时 (execute_time)")), QStringLiteral("execute"));
    auditSortSelect_->addItem(quesail::trText(QStringLiteral("按排队耗时 (queue_time)")), QStringLiteral("queue"));
    auditSortSelect_->addItem(quesail::trText(QStringLiteral("按计划耗时 (get_plan_time)")), QStringLiteral("get_plan"));
    auditSortSelect_->addItem(quesail::trText(QStringLiteral("按返回行数 (return_rows)")), QStringLiteral("return_rows"));
    row1->addWidget(auditSortSelect_, 1);

    auditMinMsSpin_ = new DecimalInput(filterCard);
    auditMinMsSpin_->setObjectName(QStringLiteral("oceanbaseAuditMinMsSpin"));
    auditMinMsSpin_->setRange(0.0, 3600000.0);
    auditMinMsSpin_->setDecimals(1);
    auditMinMsSpin_->setValue(0.0);
    auditMinMsSpin_->setPrefix(quesail::trText(QStringLiteral("阈值 ")));
    auditMinMsSpin_->setSuffix(QStringLiteral(" ms"));
    row1->addWidget(auditMinMsSpin_);

    auditLimitSpin_ = new NumberInput(filterCard);
    auditLimitSpin_->setObjectName(QStringLiteral("oceanbaseAuditLimitSpin"));
    auditLimitSpin_->setRange(10, 200);
    auditLimitSpin_->setValue(50);
    auditLimitSpin_->setPrefix(QStringLiteral("Top "));
    row1->addWidget(auditLimitSpin_);

    filterLayout->addLayout(row1);

    auto *row2 = new QHBoxLayout();
    row2->setSpacing(10);

    auditUserInput_ = new TextInput(filterCard);
    auditUserInput_->setObjectName(QStringLiteral("oceanbaseAuditUserInput"));
    auditUserInput_->setPlaceholderText(quesail::trText(QStringLiteral("用户名（可选）")));
    row2->addWidget(auditUserInput_, 1);

    auditDbInput_ = new TextInput(filterCard);
    auditDbInput_->setObjectName(QStringLiteral("oceanbaseAuditDbInput"));
    auditDbInput_->setPlaceholderText(quesail::trText(QStringLiteral("数据库/Schema（可选）")));
    row2->addWidget(auditDbInput_, 1);

    auditExcludeInnerCheck_ = new CheckBox(quesail::trText(QStringLiteral("排除内部 SQL")), filterCard);
    auditExcludeInnerCheck_->setObjectName(QStringLiteral("oceanbaseAuditExcludeInnerCheck"));
    auditExcludeInnerCheck_->setChecked(true);
    row2->addWidget(auditExcludeInnerCheck_);

    auditOnlyErrorsCheck_ = new CheckBox(quesail::trText(QStringLiteral("仅显示报错")), filterCard);
    auditOnlyErrorsCheck_->setObjectName(QStringLiteral("oceanbaseAuditOnlyErrorsCheck"));
    row2->addWidget(auditOnlyErrorsCheck_);

    auto *planCacheBtn = new PushButton(quesail::trText(QStringLiteral("生成 Plan Cache SQL")), filterCard);
    planCacheBtn->setObjectName(QStringLiteral("oceanbaseAuditPlanCacheBtn"));
    connect(planCacheBtn, &QPushButton::clicked, this, [this] { previewPlanCacheSql(); });
    row2->addWidget(planCacheBtn);

    auto *loadBtn = new PushButton(quesail::trText(QStringLiteral("查询 Top SQL")), filterCard);
    loadBtn->setObjectName(QStringLiteral("oceanbaseAuditLoadBtn"));
    loadBtn->setProperty("primary", true);
    connect(loadBtn, &QPushButton::clicked, this, [this] { refreshSqlAudit(); });
    row2->addWidget(loadBtn);

    filterLayout->addLayout(row2);
    page->addWidget(filterCard);

    auto *tableCard = createCard(
        container,
        quesail::trText(QStringLiteral("GV$OB_SQL_AUDIT 审计明细")),
        quesail::trText(QStringLiteral("耗时列均已由微秒换算为毫秒 (ms)")));
    auto *tableLayout = qobject_cast<QVBoxLayout *>(tableCard->layout());

    auditTable_ = createStyledTable(
        tableCard,
        QStringList{
            quesail::trText(QStringLiteral("租户 ID")),
            quesail::trText(QStringLiteral("用户")),
            quesail::trText(QStringLiteral("库")),
            quesail::trText(QStringLiteral("总耗时(ms)")),
            quesail::trText(QStringLiteral("执行(ms)")),
            quesail::trText(QStringLiteral("排队(ms)")),
            quesail::trText(QStringLiteral("计划(ms)")),
            quesail::trText(QStringLiteral("影响行")),
            quesail::trText(QStringLiteral("返回行")),
            QStringLiteral("RET"),
            quesail::trText(QStringLiteral("SQL 文本"))
        },
        QVector<int>{64, 86, 86, 84, 78, 74, 74, 68, 68, 52, 260});
    auditTable_->setObjectName(QStringLiteral("oceanbaseAuditTable"));
    auditTable_->setMinimumHeight(250);
    tableLayout->addWidget(auditTable_);
    page->addWidget(tableCard);

    page->addStretch(1);
    return scroll;
}

// ---------------------------------------------------------------------------
// Console & Footer
// ---------------------------------------------------------------------------

QWidget *OceanBaseToolsDialog::buildConsoleCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("oceanbaseConsoleCard"));
    quesail::ui::styleCardPanel(card);
    cards_.append(card);

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(quesail::trText(QStringLiteral("执行日志与 SQL 预览")), card);
    quesail::ui::applyRelativeFont(title, 0, true);
    header->addWidget(title);
    header->addStretch(1);

    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制")), card);
    connect(copyBtn, &QPushButton::clicked, this, [this] {
        if (console_) {
            QApplication::clipboard()->setText(console_->toPlainText());
            setStatus(quesail::trText(QStringLiteral("已复制到剪贴板")), QStringLiteral("success"));
        }
    });
    header->addWidget(copyBtn);

    auto *clearBtn = new PushButton(quesail::trText(QStringLiteral("清空")), card);
    connect(clearBtn, &QPushButton::clicked, this, [this] {
        if (console_)
            console_->clear();
    });
    header->addWidget(clearBtn);
    layout->addLayout(header);

    console_ = new MultiLineInput(card);
    console_->setObjectName(QStringLiteral("oceanbaseConsole"));
    console_->setReadOnly(true);
    console_->setProperty("i18nSkip", true);
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setStyleHint(QFont::Monospace);
    console_->setFont(mono);
    console_->setPlaceholderText(
        quesail::trText(QStringLiteral("合并指令 SQL、分区分布查询、Plan Cache 诊断 SQL 与执行日志将显示在这里")));
    layout->addWidget(console_, 1);

    return card;
}

QWidget *OceanBaseToolsDialog::buildFooterBar(QWidget *parent) {
    auto *bar = new QWidget(parent);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), bar);
    statusLabel_->setObjectName(QStringLiteral("oceanbaseStatusLabel"));
    layout->addWidget(statusLabel_, 1);

    cancelBtn_ = new PushButton(quesail::trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setObjectName(QStringLiteral("oceanbaseCancelBtn"));
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &QPushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), bar);
    closeBtn_->setObjectName(QStringLiteral("oceanbaseCloseBtn"));
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::close);
    layout->addWidget(closeBtn_);

    return bar;
}

// ---------------------------------------------------------------------------
// Theme, Logging & Worker Thread Lifecycle
// ---------------------------------------------------------------------------

void OceanBaseToolsDialog::refreshThemeStyles() {
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (cards_.at(i))
            quesail::ui::styleCardPanel(cards_.at(i));
    }
    if (modeBadge_) {
        modeBadge_->setText(oceanBaseModeDisplayName(mode_));
        modeBadge_->setProperty("badgeKind",
                                mode_ == OceanBaseMode::Oracle
                                    ? QStringLiteral("warning")
                                    : QStringLiteral("info"));
        modeBadge_->style()->unpolish(modeBadge_);
        modeBadge_->style()->polish(modeBadge_);
    }
    if (statusBadge_) {
        if (!statusLoaded_) {
            statusBadge_->setText(quesail::trText(QStringLiteral("未检测")));
            statusBadge_->setProperty("badgeKind", QStringLiteral("default"));
        } else {
            statusBadge_->setText(
                quesail::trText(QStringLiteral("租户 %1")).arg(lastTenantCount_));
            statusBadge_->setProperty("badgeKind", QStringLiteral("success"));
        }
        statusBadge_->style()->unpolish(statusBadge_);
        statusBadge_->style()->polish(statusBadge_);
    }
}

void OceanBaseToolsDialog::appendLog(const QString &text) {
    if (console_)
        console_->appendPlainText(text);
}

void OceanBaseToolsDialog::setStatus(const QString &text, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(text);
    quesail::ui::setStatusLabelTone(statusLabel_, tone);
}

void OceanBaseToolsDialog::setBusy(bool busy, const QString &statusText) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    if (refreshStatusBtn_)
        refreshStatusBtn_->setEnabled(!busy);
    if (!statusText.isEmpty())
        setStatus(statusText, busy ? QStringLiteral("info") : QString());
}

void OceanBaseToolsDialog::cancelActiveTask() {
    if (activeCancel_)
        activeCancel_->store(true);
    if (busy_)
        setStatus(quesail::trText(QStringLiteral("正在取消当前任务")), QStringLiteral("warning"));
}

void OceanBaseToolsDialog::startAsyncTask(const QString &title,
                                          std::function<void(const Cancellation &)> work,
                                          std::function<void()> onSuccess) {
    if (busy_) {
        setStatus(quesail::trText(QStringLiteral("已有任务正在执行，请稍候或先取消")), QStringLiteral("warning"));
        return;
    }
    if (activeThread_) {
        if (activeThread_->isFinished()) {
            delete activeThread_;
            activeThread_ = nullptr;
        } else {
            return;
        }
    }

    activeCancel_ = cancellation();
    const Cancellation token = activeCancel_;
    setBusy(true, quesail::trText(QStringLiteral("正在执行：%1")).arg(title));

    QPointer<OceanBaseToolsDialog> self(this);
    auto *thread = QThread::create(
        [self, token, title, work = std::move(work), onSuccess = std::move(onSuccess)]() mutable {
            QString errorText;
            bool cancelled = false;
            try {
                if (token->load()) {
                    cancelled = true;
                } else {
                    work(token);
                    if (token->load())
                        cancelled = true;
                }
            } catch (const std::exception &e) {
                errorText = QString::fromUtf8(e.what());
            } catch (...) {
                errorText = quesail::trText(QStringLiteral("执行任务时发生未知异常"));
            }

            if (!self)
                return;
            QMetaObject::invokeMethod(
                self.data(),
                [self, title, errorText, cancelled, onSuccess = std::move(onSuccess)]() mutable {
                    if (!self)
                        return;
                    if (self->activeThread_) {
                        self->activeThread_->wait(200);
                        self->activeThread_->deleteLater();
                        self->activeThread_ = nullptr;
                    }
                    self->activeCancel_.reset();
                    self->setBusy(false);
                    if (cancelled) {
                        self->setStatus(quesail::trText(QStringLiteral("任务已取消：%1")).arg(title),
                                        QStringLiteral("warning"));
                        return;
                    }
                    if (!errorText.isEmpty()) {
                        self->appendLog(quesail::trText(QStringLiteral("[错误] %1：%2")).arg(title, errorText));
                        self->setStatus(quesail::trText(QStringLiteral("失败：%1")).arg(errorText),
                                        QStringLiteral("error"));
                        return;
                    }
                    if (onSuccess)
                        onSuccess();
                    self->setStatus(quesail::trText(QStringLiteral("完成：%1")).arg(title),
                                    QStringLiteral("success"));
                },
                Qt::QueuedConnection);
        });
    activeThread_ = thread;
    thread->start();
}

// ---------------------------------------------------------------------------
// Data Loading & Action Slots
// ---------------------------------------------------------------------------

void OceanBaseToolsDialog::refreshStatusOverview() {
    refreshTenantsAndResources();
}

void OceanBaseToolsDialog::refreshTenantsAndResources() {
    const ConnectionProfile profile = profile_;
    auto tenantsOut = std::make_shared<QVector<OceanBaseTenantEntry>>();
    auto poolsOut = std::make_shared<QVector<OceanBaseResourcePoolEntry>>();
    auto cfgsOut = std::make_shared<QVector<OceanBaseUnitConfigEntry>>();
    auto unitsOut = std::make_shared<QVector<OceanBaseUnitEntry>>();

    startAsyncTask(
        quesail::trText(QStringLiteral("刷新租户与资源单元")),
        [profile, tenantsOut, poolsOut, cfgsOut, unitsOut](const Cancellation &cancel) {
            *tenantsOut = fetchOceanBaseTenants(profile, cancel);
            if (!cancel->load())
                *poolsOut = fetchOceanBaseResourcePools(profile, cancel);
            if (!cancel->load())
                *cfgsOut = fetchOceanBaseUnitConfigs(profile, cancel);
            if (!cancel->load())
                *unitsOut = fetchOceanBaseUnits(profile, cancel);
        },
        [this, tenantsOut, poolsOut, cfgsOut, unitsOut] {
            tenants_ = *tenantsOut;
            lastTenantCount_ = int(tenants_.size());
            statusLoaded_ = true;
            refreshThemeStyles();
            populateTenantsTable(tenants_);
            populatePoolsTable(*poolsOut);
            populateUnitConfigsTable(*cfgsOut);
            populateUnitsTable(*unitsOut);
            appendLog(quesail::trText(QStringLiteral("已刷新：%1 个租户，%2 个资源池，%3 个规格，%4 个 Unit"))
                          .arg(int(tenantsOut->size()))
                          .arg(int(poolsOut->size()))
                          .arg(int(cfgsOut->size()))
                          .arg(int(unitsOut->size())));
        });
}

void OceanBaseToolsDialog::populateTenantsTable(const QVector<OceanBaseTenantEntry> &rows) {
    tenantTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &e = rows.at(i);
        tenantTable_->setItem(i, 0, makeNumericItem(e.tenantId));
        tenantTable_->setItem(i, 1, makeTextItem(e.tenantName));
        tenantTable_->setItem(i, 2, makeTextItem(e.tenantType));
        tenantTable_->setItem(i, 3, makeTextItem(e.compatibilityMode));
        tenantTable_->setItem(i, 4, makeTextItem(e.status));
        tenantTable_->setItem(i, 5, makeTextItem(e.primaryZone));
        tenantTable_->setItem(i, 6, makeTextItem(e.locality));
    }
}

void OceanBaseToolsDialog::populatePoolsTable(const QVector<OceanBaseResourcePoolEntry> &rows) {
    poolTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &e = rows.at(i);
        poolTable_->setItem(i, 0, makeNumericItem(e.resourcePoolId));
        poolTable_->setItem(i, 1, makeTextItem(e.name));
        poolTable_->setItem(i, 2, makeNumericItem(e.unitConfigId));
        poolTable_->setItem(i, 3, makeNumericItem(e.unitCount));
        poolTable_->setItem(i, 4, makeTextItem(e.zoneList));
        poolTable_->setItem(i, 5, makeNumericItem(e.tenantId));
        poolTable_->setItem(i, 6, makeTextItem(e.replicaType));
    }
}

void OceanBaseToolsDialog::populateUnitConfigsTable(const QVector<OceanBaseUnitConfigEntry> &rows) {
    unitConfigTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &e = rows.at(i);
        unitConfigTable_->setItem(i, 0, makeNumericItem(e.unitConfigId));
        unitConfigTable_->setItem(i, 1, makeTextItem(e.name));
        unitConfigTable_->setItem(i, 2, makeDoubleItem(e.maxCpu, 1));
        unitConfigTable_->setItem(i, 3, makeDoubleItem(e.minCpu, 1));
        unitConfigTable_->setItem(i, 4, makeTextItem(formatBytes(e.memorySizeBytes)));
        unitConfigTable_->setItem(i, 5, makeTextItem(formatBytes(e.logDiskSizeBytes)));
        unitConfigTable_->setItem(i, 6, makeNumericItem(e.maxIops));
        unitConfigTable_->setItem(i, 7, makeNumericItem(e.minIops));
    }
}

void OceanBaseToolsDialog::populateUnitsTable(const QVector<OceanBaseUnitEntry> &rows) {
    unitTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &e = rows.at(i);
        unitTable_->setItem(i, 0, makeNumericItem(e.unitId));
        unitTable_->setItem(i, 1, makeNumericItem(e.resourcePoolId));
        unitTable_->setItem(i, 2, makeTextItem(e.zone));
        unitTable_->setItem(i, 3, makeTextItem(e.svrIp));
        unitTable_->setItem(i, 4, makeNumericItem(e.svrPort));
        unitTable_->setItem(i, 5, makeTextItem(e.status));
        unitTable_->setItem(i, 6, makeTextItem(e.migrateFromSvrIp));
        unitTable_->setItem(i, 7, makeTextItem(e.manualMigrationFlag));
    }
}

void OceanBaseToolsDialog::refreshCompactionInfo() {
    const ConnectionProfile profile = profile_;
    const QString tenantId = progressTenantIdInput_->text().trimmed();
    QString previewProgress;
    try {
        previewProgress = buildOceanBaseCompactionProgressSql(mode_, tenantId, 100);
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    appendLog(quesail::trText(QStringLiteral("-- 查询 Tablet 合并进度\n%1;")).arg(previewProgress));

    auto compOut = std::make_shared<QVector<OceanBaseCompactionEntry>>();
    auto progOut = std::make_shared<QVector<OceanBaseCompactionProgressEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("刷新合并与转储状态")),
        [profile, tenantId, compOut, progOut](const Cancellation &cancel) {
            *compOut = fetchOceanBaseCompaction(profile, cancel);
            if (!cancel->load())
                *progOut = fetchOceanBaseCompactionProgress(profile, tenantId, 100, cancel);
        },
        [this, compOut, progOut] {
            populateCompactionTable(*compOut);
            populateProgressTable(*progOut);
            appendLog(quesail::trText(QStringLiteral("已加载 %1 条合并状态，%2 条 Tablet 进度"))
                          .arg(int(compOut->size()))
                          .arg(int(progOut->size())));
        });
}

void OceanBaseToolsDialog::previewFreezeSql(OceanBaseFreezeAction action) {
    try {
        const QString tenant = freezeTenantNameInput_->text().trimmed();
        const QString sql = buildOceanBaseFreezeSql(action, tenant);
        const QString header = quesail::trText(QStringLiteral("-- OceanBase %1 合并/转储指令预览"))
                                   .arg(oceanBaseModeDisplayName(mode_));
        appendLog(header + QLatin1Char('\n') + sql + QLatin1Char(';'));
        setStatus(quesail::trText(QStringLiteral("已生成合并/转储 SQL 预览")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
    }
}

void OceanBaseToolsDialog::executeFreezeAction(OceanBaseFreezeAction action) {
    QString sql;
    try {
        sql = buildOceanBaseFreezeSql(action, freezeTenantNameInput_->text().trimmed());
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }

    const auto ans = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("确认执行运维指令")),
        quesail::trText(QStringLiteral("确认在当前 OceanBase 实例执行以下指令？\n\n%1")).arg(sql),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;

    appendLog(sql + QLatin1Char(';'));
    const ConnectionProfile profile = profile_;
    startAsyncTask(
        sql,
        [profile, sql](const Cancellation &cancel) { executeOceanBaseDbaSql(profile, sql, cancel); },
        [this] { refreshCompactionInfo(); });
}

void OceanBaseToolsDialog::populateCompactionTable(const QVector<OceanBaseCompactionEntry> &rows) {
    compactionTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &e = rows.at(i);
        compactionTable_->setItem(i, 0, makeTextItem(e.frozenScn));
        compactionTable_->setItem(i, 1, makeTextItem(e.globalBroadcastScn));
        compactionTable_->setItem(i, 2, makeTextItem(e.status));
        compactionTable_->setItem(i, 3, makeTextItem(e.startTime));
        compactionTable_->setItem(i, 4, makeTextItem(e.lastFinishTime));
        compactionTable_->setItem(i, 5, makeTextItem(e.error));
    }
}

void OceanBaseToolsDialog::populateProgressTable(
    const QVector<OceanBaseCompactionProgressEntry> &rows) {
    progressTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &e = rows.at(i);
        progressTable_->setItem(i, 0, makeTextItem(e.svrIp));
        progressTable_->setItem(i, 1, makeNumericItem(e.svrPort));
        progressTable_->setItem(i, 2, makeNumericItem(e.tenantId));
        progressTable_->setItem(i, 3, makeNumericItem(e.lsId));
        progressTable_->setItem(i, 4, makeTextItem(e.type));
        progressTable_->setItem(i, 5, makeTextItem(e.compactionScn));
        progressTable_->setItem(i, 6, makeTextItem(e.status));
        progressTable_->setItem(i, 7, makeNumericItem(e.totalTabletCount));
        progressTable_->setItem(i, 8, makeNumericItem(e.unfinishedTabletCount));
        progressTable_->setItem(i, 9, makeTextItem(e.progress));
        progressTable_->setItem(i, 10, makeTextItem(e.startTime));
    }
}

void OceanBaseToolsDialog::previewTableLocationsSql() {
    try {
        const QString sql = buildOceanBaseTableLocationsSql(
            mode_, locDbInput_->text(), locTableInput_->text(), locLimitSpin_->value());
        appendLog(quesail::trText(QStringLiteral("-- 分区与 Leader 分布查询\n%1;")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成分区分布查询 SQL")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
    }
}

void OceanBaseToolsDialog::refreshTableLocations() {
    const QString db = locDbInput_->text();
    const QString table = locTableInput_->text();
    const int limit = locLimitSpin_->value();
    QString previewSql;
    try {
        previewSql = buildOceanBaseTableLocationsSql(mode_, db, table, limit);
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    appendLog(quesail::trText(QStringLiteral("-- 分区与 Leader 分布查询\n%1;")).arg(previewSql));

    const ConnectionProfile profile = profile_;
    auto out = std::make_shared<QVector<OceanBaseTableLocationEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("查询分区与 Leader 分布")),
        [profile, db, table, limit, out](const Cancellation &cancel) {
            *out = fetchOceanBaseTableLocations(profile, db, table, limit, cancel);
        },
        [this, out] {
            populateLocationsTable(*out);
            const OceanBaseLocationSummary sum = summarizeOceanBaseTableLocations(*out);
            QStringList zoneParts;
            for (auto it = sum.leadersByZone.constBegin(); it != sum.leadersByZone.constEnd(); ++it) {
                zoneParts.append(QStringLiteral("%1:%2").arg(it.key()).arg(it.value()));
            }
            const QString zoneSummary = zoneParts.isEmpty()
                                            ? QStringLiteral("-")
                                            : zoneParts.join(QStringLiteral(", "));
            locSummaryLabel_->setText(
                quesail::trText(QStringLiteral("总副本：%1  |  Leader：%2  |  Follower：%3  |  数据量：%4  |  占用：%5  |  Zone Leader：%6"))
                    .arg(sum.totalReplicas)
                    .arg(sum.leaderCount)
                    .arg(sum.followerCount)
                    .arg(formatBytes(sum.totalDataBytes), formatBytes(sum.totalRequiredBytes), zoneSummary));
            appendLog(quesail::trText(QStringLiteral("已加载 %1 条副本记录（Leader=%2）"))
                          .arg(sum.totalReplicas)
                          .arg(sum.leaderCount));
        });
}

void OceanBaseToolsDialog::populateLocationsTable(const QVector<OceanBaseTableLocationEntry> &rows) {
    locTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &e = rows.at(i);
        locTable_->setItem(i, 0, makeTextItem(e.databaseName));
        locTable_->setItem(i, 1, makeTextItem(e.tableName));
        locTable_->setItem(i, 2, makeTextItem(e.tableType));
        locTable_->setItem(i, 3, makeTextItem(e.partitionName));
        locTable_->setItem(i, 4, makeTextItem(e.role));
        locTable_->setItem(i, 5, makeTextItem(formatServerEndpoint(e.svrIp, e.svrPort)));
        locTable_->setItem(i, 6, makeTextItem(e.zone));
        locTable_->setItem(i, 7, makeNumericItem(e.lsId));
        locTable_->setItem(i, 8, makeTextItem(formatBytes(e.dataSizeBytes)));
        locTable_->setItem(i, 9, makeTextItem(formatBytes(e.requiredSizeBytes)));
    }
}

OceanBaseSqlAuditFilter OceanBaseToolsDialog::collectSqlAuditFilter() const {
    OceanBaseSqlAuditFilter filter;
    filter.limit = auditLimitSpin_->value();
    filter.sortBy = auditSortSelect_->currentData().toString();
    filter.minElapsedMs = auditMinMsSpin_->value();
    filter.excludeInnerSql = auditExcludeInnerCheck_->isChecked();
    filter.onlyErrors = auditOnlyErrorsCheck_->isChecked();
    filter.userFilter = auditUserInput_->text();
    filter.dbFilter = auditDbInput_->text();
    return filter;
}

void OceanBaseToolsDialog::refreshSqlAudit() {
    const OceanBaseSqlAuditFilter filter = collectSqlAuditFilter();
    QString previewSql;
    try {
        previewSql = buildOceanBaseSqlAuditSql(mode_, filter);
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    appendLog(quesail::trText(QStringLiteral("-- SQL 审计查询\n%1;")).arg(previewSql));

    const ConnectionProfile profile = profile_;
    auto out = std::make_shared<QVector<OceanBaseSqlAuditEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("查询 GV$OB_SQL_AUDIT")),
        [profile, filter, out](const Cancellation &cancel) {
            *out = fetchOceanBaseSqlAudit(profile, filter, cancel);
        },
        [this, out] {
            populateSqlAuditTable(*out);
            appendLog(quesail::trText(QStringLiteral("已加载 %1 条 SQL 审计记录")).arg(int(out->size())));
        });
}

void OceanBaseToolsDialog::previewPlanCacheSql() {
    try {
        const QString sql = buildOceanBasePlanCacheStatSql(mode_, auditLimitSpin_->value());
        appendLog(quesail::trText(QStringLiteral("-- Plan Cache 统计查询\n%1;")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成 Plan Cache 统计查询 SQL")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
    }
}

void OceanBaseToolsDialog::populateSqlAuditTable(const QVector<OceanBaseSqlAuditEntry> &rows) {
    auditTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &e = rows.at(i);
        auditTable_->setItem(i, 0, makeNumericItem(e.tenantId));
        auditTable_->setItem(i, 1, makeTextItem(e.userName));
        auditTable_->setItem(i, 2, makeTextItem(e.dbName));
        auditTable_->setItem(i, 3, makeDoubleItem(e.elapsedMs, 2));
        auditTable_->setItem(i, 4, makeDoubleItem(e.executeMs, 2));
        auditTable_->setItem(i, 5, makeDoubleItem(e.queueMs, 2));
        auditTable_->setItem(i, 6, makeDoubleItem(e.getPlanMs, 2));
        auditTable_->setItem(i, 7, makeNumericItem(e.affectedRows));
        auditTable_->setItem(i, 8, makeNumericItem(e.returnRows));
        auditTable_->setItem(i, 9, makeNumericItem(e.retCode));
        auditTable_->setItem(i, 10, makeTextItem(e.querySql));
    }
}

} // namespace quesail::ui
