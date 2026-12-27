// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cloud_dw_tools_dialog.hpp"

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
        const Qt::Alignment align =
            (c < int(aligns.size())) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString numText(qint64 value) { return QString::number(value); }
QString fixedText(double value, int prec = 2) { return QString::number(value, 'f', prec); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("cloud") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("default") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed();
    if (!user.isEmpty()) {
        return QStringLiteral("%1  ·  %2@%3:%4  ·  %5")
            .arg(name, user, host)
            .arg(profile.port)
            .arg(db);
    }
    return QStringLiteral("%1  ·  %2:%3  ·  %4")
        .arg(name, host)
        .arg(profile.port)
        .arg(db);
}

QString defaultExportUriForEngine(CloudDwDbaEngine engine) {
    if (engine == CloudDwDbaEngine::BigQuery)
        return QStringLiteral("gs://<BUCKET>/export/*.parquet");
    if (engine == CloudDwDbaEngine::Redshift)
        return QStringLiteral("s3://<BUCKET>/export/");
    return QStringLiteral("<EXPORT_URI>");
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

CloudDwToolsDialog::CloudDwToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent),
      profile_(profile),
      engine_(detectCloudDwDbaEngine(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("cloudDwToolsDialog"));
    setWindowTitle(trText(QStringLiteral("云数仓 DBA 工具箱（%1）"))
                       .arg(cloudDwDbaEngineDisplayName(engine_)));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

CloudDwToolsDialog::~CloudDwToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void CloudDwToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("cloudDwSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("作业、Slot 与扫描成本")),
        trText(QStringLiteral("存储、分片与表膨胀")),
        trText(QStringLiteral("锁等待与活跃会话")),
        trText(QStringLiteral("维护、物化视图与导出向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("cloudDwPages"));
    auto wrapTab = [&](QWidget *mainPage, const QString &mainLabel, QWidget *extra, const QString &extraLabel) {
        auto *tabs = new QTabWidget(pages_);
        tabs->addTab(mainPage, mainLabel);
        tabs->addTab(extra, extraLabel);
        return tabs;
    };
    distPlanViewer_ = new DistributedPlanViewerWidget(profile_.driver, pages_);
    ddlDecompiler_ = new LakehouseDdlDecompilerWidget(profile_.driver, pages_);
    pages_->addWidget(wrapTab(buildJobCostPage(), trText(QStringLiteral("作业成本")), distPlanViewer_, trText(QStringLiteral("分布式执行计划"))));
    pages_->addWidget(wrapTab(buildStoragePage(), trText(QStringLiteral("存储与膨胀")), ddlDecompiler_, trText(QStringLiteral("DDL 反编译"))));
    pages_->addWidget(buildLocksAndSessionsPage());
    pages_->addWidget(buildMaintenancePage());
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

QFrame *CloudDwToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *CloudDwToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *CloudDwToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *CloudDwToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("云数仓 DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(cloudDwDbaEngineDisplayName(engine_), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("cloudDwEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("cloudDwStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("cloudDwRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *CloudDwToolsDialog::buildJobCostPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    const QString sourceLabel =
        engine_ == CloudDwDbaEngine::BigQuery
            ? trText(QStringLiteral("作业、Slot 与扫描成本（JOBS_BY_PROJECT）"))
            : (engine_ == CloudDwDbaEngine::Redshift
                   ? trText(QStringLiteral("查询日志与耗时分析（SVL_QLOG）"))
                   : trText(QStringLiteral("查询日志与资源消耗（hologres.hg_query_log）")));

    auto *card = makeCard(container);
    auto *layout = makeCardLayout(card, sourceLabel);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);

    const QString defaultRegion = profile_.bigQueryLocation.trimmed().isEmpty()
                                      ? QStringLiteral("region-us")
                                      : profile_.bigQueryLocation.trimmed().toLower();
    jobRegionInput_ = new TextInput(card);
    jobRegionInput_->setText(defaultRegion);
    jobRegionInput_->setPlaceholderText(QStringLiteral("region-us"));
    jobRegionInput_->setMinimumWidth(116);
    jobRegionInput_->setMaximumWidth(150);
    if (engine_ == CloudDwDbaEngine::BigQuery) {
        filterRow->addWidget(new QLabel(trText(QStringLiteral("区域：")), card));
        filterRow->addWidget(jobRegionInput_);
    } else {
        jobRegionInput_->setVisible(false);
    }

    filterRow->addWidget(new QLabel(trText(QStringLiteral("回溯小时：")), card));
    jobHoursSpin_ = new NumberInput(card);
    jobHoursSpin_->setRange(1, 720);
    jobHoursSpin_->setValue(24);
    jobHoursSpin_->setMaximumWidth(84);
    filterRow->addWidget(jobHoursSpin_);

    filterRow->addWidget(new QLabel(trText(QStringLiteral("最小秒数：")), card));
    jobMinDurSpin_ = new DecimalInput(card);
    jobMinDurSpin_->setRange(0.0, 86400.0);
    jobMinDurSpin_->setDecimals(2);
    jobMinDurSpin_->setValue(0.0);
    jobMinDurSpin_->setMaximumWidth(90);
    filterRow->addWidget(jobMinDurSpin_);

    filterRow->addWidget(new QLabel(trText(QStringLiteral("条数上限：")), card));
    jobLimitSpin_ = new NumberInput(card);
    jobLimitSpin_->setRange(1, 500);
    jobLimitSpin_->setValue(100);
    jobLimitSpin_->setMaximumWidth(84);
    filterRow->addWidget(jobLimitSpin_);
    filterRow->addStretch(1);

    auto *previewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    previewBtn->setObjectName(QStringLiteral("cloudDwPreviewJobCostBtn"));
    connect(previewBtn, &PushButton::clicked, this, [this] { previewJobCostSql(); });
    jobLoadBtn_ = new PushButton(trText(QStringLiteral("查询作业")), card);
    jobLoadBtn_->setProperty("primary", true);
    connect(jobLoadBtn_, &PushButton::clicked, this, [this] { onLoadJobCost(); });
    filterRow->addWidget(previewBtn);
    filterRow->addWidget(jobLoadBtn_);
    layout->addLayout(filterRow);

    jobCostTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("作业 / 查询 ID")),
            trText(QStringLiteral("用户")),
            trText(QStringLiteral("状态")),
            trText(QStringLiteral("耗时 (ms)")),
            trText(QStringLiteral("扫描 / 读取")),
            trText(QStringLiteral("计费字节")),
            trText(QStringLiteral("Slot / CPU (ms)")),
            trText(QStringLiteral("开始时间")),
            trText(QStringLiteral("SQL 摘要"))
        },
        QVector<int>{130, 110, 76, 86, 94, 94, 100, 138, 200},
        QStringLiteral("cloudDwJobCostTable"),
        card);
    jobCostTable_->setMinimumHeight(280);
    layout->addWidget(jobCostTable_);
    pageLayout->addWidget(card);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CloudDwToolsDialog::buildStoragePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    const QString sourceLabel =
        engine_ == CloudDwDbaEngine::BigQuery
            ? trText(QStringLiteral("表存储与时间旅行开销（TABLE_STORAGE）"))
            : (engine_ == CloudDwDbaEngine::Redshift
                   ? trText(QStringLiteral("表存储、倾斜与表膨胀（SVV_TABLE_INFO）"))
                   : trText(QStringLiteral("表存储与分片状态（hologres.hg_table_storage_status）")));

    auto *card = makeCard(container);
    auto *layout = makeCardLayout(card, sourceLabel);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);

    const QString defaultRegion = profile_.bigQueryLocation.trimmed().isEmpty()
                                      ? QStringLiteral("region-us")
                                      : profile_.bigQueryLocation.trimmed().toLower();
    storageRegionInput_ = new TextInput(card);
    storageRegionInput_->setText(defaultRegion);
    storageRegionInput_->setPlaceholderText(QStringLiteral("region-us"));
    storageRegionInput_->setMinimumWidth(116);
    storageRegionInput_->setMaximumWidth(140);
    if (engine_ == CloudDwDbaEngine::BigQuery) {
        filterRow->addWidget(new QLabel(trText(QStringLiteral("区域：")), card));
        filterRow->addWidget(storageRegionInput_);
    } else {
        storageRegionInput_->setVisible(false);
    }

    filterRow->addWidget(new QLabel(trText(QStringLiteral("Schema：")), card));
    storageSchemaInput_ = new TextInput(card);
    storageSchemaInput_->setPlaceholderText(trText(QStringLiteral("可选过滤")));
    storageSchemaInput_->setMaximumWidth(140);
    filterRow->addWidget(storageSchemaInput_);

    filterRow->addWidget(new QLabel(trText(QStringLiteral("表名：")), card));
    storageTableInput_ = new TextInput(card);
    storageTableInput_->setPlaceholderText(trText(QStringLiteral("可选过滤")));
    storageTableInput_->setMaximumWidth(140);
    filterRow->addWidget(storageTableInput_);

    storageLimitSpin_ = new NumberInput(card);
    storageLimitSpin_->setRange(1, 500);
    storageLimitSpin_->setValue(100);
    storageLimitSpin_->setMaximumWidth(80);
    filterRow->addWidget(storageLimitSpin_);
    filterRow->addStretch(1);

    auto *previewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    previewBtn->setObjectName(QStringLiteral("cloudDwPreviewStorageBtn"));
    connect(previewBtn, &PushButton::clicked, this, [this] { previewTableStorageSql(); });
    storageLoadBtn_ = new PushButton(trText(QStringLiteral("查询存储")), card);
    storageLoadBtn_->setProperty("primary", true);
    connect(storageLoadBtn_, &PushButton::clicked, this, [this] { onLoadTableStorage(); });
    filterRow->addWidget(previewBtn);
    filterRow->addWidget(storageLoadBtn_);
    layout->addLayout(filterRow);

    storageTable_ = makeStyledTable(
        QStringList{
            QStringLiteral("Schema"),
            trText(QStringLiteral("表名")),
            trText(QStringLiteral("行数")),
            trText(QStringLiteral("总容量")),
            trText(QStringLiteral("活跃 / 热存")),
            trText(QStringLiteral("长期 / 冷存")),
            trText(QStringLiteral("未排序 %")),
            trText(QStringLiteral("分片数")),
            trText(QStringLiteral("分布 / 存储模式"))
        },
        QVector<int>{110, 140, 96, 94, 94, 94, 78, 70, 140},
        QStringLiteral("cloudDwStorageTable"),
        card);
    storageTable_->setMinimumHeight(280);
    layout->addWidget(storageTable_);
    pageLayout->addWidget(card);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CloudDwToolsDialog::buildLocksAndSessionsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    const QString sourceLabel =
        engine_ == CloudDwDbaEngine::BigQuery
            ? trText(QStringLiteral("活跃运行作业（PENDING / RUNNING）"))
            : (engine_ == CloudDwDbaEngine::Redshift
                   ? trText(QStringLiteral("锁等待与活跃会话（STV_LOCKS）"))
                   : trText(QStringLiteral("锁等待与活跃会话（pg_locks / pg_stat_activity）")));

    auto *locksCard = makeCard(container);
    auto *locksLayout = makeCardLayout(locksCard, sourceLabel);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);
    const QString defaultRegion = profile_.bigQueryLocation.trimmed().isEmpty()
                                      ? QStringLiteral("region-us")
                                      : profile_.bigQueryLocation.trimmed().toLower();
    lockRegionInput_ = new TextInput(locksCard);
    lockRegionInput_->setText(defaultRegion);
    lockRegionInput_->setMaximumWidth(150);
    if (engine_ == CloudDwDbaEngine::BigQuery) {
        filterRow->addWidget(new QLabel(trText(QStringLiteral("区域：")), locksCard));
        filterRow->addWidget(lockRegionInput_);
    } else {
        lockRegionInput_->setVisible(false);
    }

    filterRow->addWidget(new QLabel(trText(QStringLiteral("条数上限：")), locksCard));
    lockLimitSpin_ = new NumberInput(locksCard);
    lockLimitSpin_->setRange(1, 500);
    lockLimitSpin_->setValue(100);
    lockLimitSpin_->setMaximumWidth(84);
    filterRow->addWidget(lockLimitSpin_);
    filterRow->addStretch(1);

    auto *previewLocksBtn = new PushButton(trText(QStringLiteral("预览 SQL")), locksCard);
    previewLocksBtn->setObjectName(QStringLiteral("cloudDwPreviewLocksBtn"));
    connect(previewLocksBtn, &PushButton::clicked, this, [this] { previewLocksSql(); });
    locksLoadBtn_ = new PushButton(trText(QStringLiteral("刷新会话")), locksCard);
    locksLoadBtn_->setProperty("primary", true);
    connect(locksLoadBtn_, &PushButton::clicked, this, [this] { onLoadLocksAndSessions(); });
    filterRow->addWidget(previewLocksBtn);
    filterRow->addWidget(locksLoadBtn_);
    locksLayout->addLayout(filterRow);

    locksTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("PID / 作业 ID")),
            trText(QStringLiteral("用户")),
            trText(QStringLiteral("数据库 / 类型")),
            trText(QStringLiteral("目标对象")),
            trText(QStringLiteral("锁模式")),
            trText(QStringLiteral("状态")),
            trText(QStringLiteral("已授予")),
            trText(QStringLiteral("等待 / Slot")),
            trText(QStringLiteral("开始时间"))
        },
        QVector<int>{116, 106, 98, 120, 118, 86, 66, 96, 140},
        QStringLiteral("cloudDwLocksTable"),
        locksCard);
    locksTable_->setMinimumHeight(210);
    locksLayout->addWidget(locksTable_);
    pageLayout->addWidget(locksCard);

    auto *cancelCard = makeCard(container);
    auto *cancelLayout = makeCardLayout(
        cancelCard,
        engine_ == CloudDwDbaEngine::BigQuery
            ? trText(QStringLiteral("取消活跃作业（CLI 预览）"))
            : (engine_ == CloudDwDbaEngine::Redshift
                   ? trText(QStringLiteral("取消会话（CANCEL <pid>）"))
                   : trText(QStringLiteral("终止会话（pg_terminate_backend）"))));

    auto *cancelRow = new QHBoxLayout();
    cancelRow->setSpacing(8);
    cancelRow->addWidget(new QLabel(
        engine_ == CloudDwDbaEngine::BigQuery
            ? trText(QStringLiteral("作业 ID："))
            : trText(QStringLiteral("会话 PID：")),
        cancelCard));
    cancelSessionInput_ = new TextInput(cancelCard);
    cancelSessionInput_->setPlaceholderText(
        engine_ == CloudDwDbaEngine::BigQuery
            ? QStringLiteral("<JOB_ID>")
            : trText(QStringLiteral("输入正整数 PID")));
    cancelRow->addWidget(cancelSessionInput_, 1);

    auto *fillBtn = new PushButton(trText(QStringLiteral("从选中行填充")), cancelCard);
    connect(fillBtn, &PushButton::clicked, this, [this] { onFillCancelFromSelected(); });
    auto *previewCancelBtn = new PushButton(trText(QStringLiteral("预览取消命令")), cancelCard);
    previewCancelBtn->setObjectName(QStringLiteral("cloudDwPreviewCancelSessionBtn"));
    connect(previewCancelBtn, &PushButton::clicked, this, [this] { previewCancelSessionSql(); });
    cancelSessionExecBtn_ = new PushButton(trText(QStringLiteral("执行取消")), cancelCard);
    cancelSessionExecBtn_->setEnabled(engine_ != CloudDwDbaEngine::BigQuery);
    connect(cancelSessionExecBtn_, &PushButton::clicked, this, [this] { onExecuteCancelSession(); });

    cancelRow->addWidget(fillBtn);
    cancelRow->addWidget(previewCancelBtn);
    cancelRow->addWidget(cancelSessionExecBtn_);
    cancelLayout->addLayout(cancelRow);
    pageLayout->addWidget(cancelCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CloudDwToolsDialog::buildMaintenancePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: VACUUM & ANALYZE
    auto *maintCard = makeCard(container);
    auto *maintLayout = makeCardLayout(
        maintCard, trText(QStringLiteral("表维护（VACUUM / ANALYZE）")));
    auto *maintForm = new QFormLayout();
    maintForm->setSpacing(8);

    maintSchemaInput_ = new TextInput(maintCard);
    maintSchemaInput_->setPlaceholderText(
        engine_ == CloudDwDbaEngine::BigQuery
            ? QStringLiteral("dataset")
            : QStringLiteral("public"));
    maintTableInput_ = new TextInput(maintCard);
    maintTableInput_->setPlaceholderText(QStringLiteral("events"));
    vacuumModeSelect_ = new Select(maintCard);
    vacuumModeSelect_->addItem(trText(QStringLiteral("默认")), QString{});
    if (engine_ == CloudDwDbaEngine::Redshift) {
        vacuumModeSelect_->addItem(QStringLiteral("FULL"), QStringLiteral("FULL"));
        vacuumModeSelect_->addItem(QStringLiteral("SORT ONLY"), QStringLiteral("SORT ONLY"));
        vacuumModeSelect_->addItem(QStringLiteral("DELETE ONLY"), QStringLiteral("DELETE ONLY"));
        vacuumModeSelect_->addItem(QStringLiteral("REINDEX"), QStringLiteral("REINDEX"));
    } else if (engine_ == CloudDwDbaEngine::Hologres) {
        vacuumModeSelect_->addItem(QStringLiteral("FULL"), QStringLiteral("FULL"));
        vacuumModeSelect_->addItem(QStringLiteral("ANALYZE"), QStringLiteral("ANALYZE"));
    }

    maintForm->addRow(
        engine_ == CloudDwDbaEngine::BigQuery
            ? trText(QStringLiteral("数据集："))
            : trText(QStringLiteral("Schema：")),
        maintSchemaInput_);
    maintForm->addRow(trText(QStringLiteral("表名：")), maintTableInput_);
    maintForm->addRow(trText(QStringLiteral("VACUUM 模式：")), vacuumModeSelect_);
    maintLayout->addLayout(maintForm);

    auto *maintBtnRow = new QHBoxLayout();
    maintBtnRow->addStretch(1);
    auto *previewVacBtn = new PushButton(trText(QStringLiteral("预览 VACUUM")), maintCard);
    previewVacBtn->setObjectName(QStringLiteral("cloudDwPreviewVacuumBtn"));
    connect(previewVacBtn, &PushButton::clicked, this, [this] { previewVacuumSql(); });
    vacuumExecBtn_ = new PushButton(trText(QStringLiteral("执行 VACUUM")), maintCard);
    vacuumExecBtn_->setEnabled(engine_ != CloudDwDbaEngine::BigQuery);
    connect(vacuumExecBtn_, &PushButton::clicked, this, [this] { onExecuteVacuum(); });
    auto *previewAnaBtn = new PushButton(trText(QStringLiteral("预览 ANALYZE")), maintCard);
    previewAnaBtn->setObjectName(QStringLiteral("cloudDwPreviewAnalyzeBtn"));
    connect(previewAnaBtn, &PushButton::clicked, this, [this] { previewAnalyzeSql(); });
    analyzeExecBtn_ = new PushButton(trText(QStringLiteral("执行 ANALYZE")), maintCard);
    analyzeExecBtn_->setEnabled(engine_ != CloudDwDbaEngine::BigQuery);
    connect(analyzeExecBtn_, &PushButton::clicked, this, [this] { onExecuteAnalyze(); });
    maintBtnRow->addWidget(previewVacBtn);
    maintBtnRow->addWidget(vacuumExecBtn_);
    maintBtnRow->addWidget(previewAnaBtn);
    maintBtnRow->addWidget(analyzeExecBtn_);
    maintLayout->addLayout(maintBtnRow);
    pageLayout->addWidget(maintCard);

    // Card 2: Materialized View Refresh
    auto *mvCard = makeCard(container);
    auto *mvLayout = makeCardLayout(mvCard, trText(QStringLiteral("物化视图刷新模板")));
    auto *mvRow = new QHBoxLayout();
    mvRow->setSpacing(8);
    mvSchemaInput_ = new TextInput(mvCard);
    mvSchemaInput_->setPlaceholderText(
        engine_ == CloudDwDbaEngine::BigQuery ? QStringLiteral("dataset") : QStringLiteral("public"));
    mvNameInput_ = new TextInput(mvCard);
    mvNameInput_->setPlaceholderText(QStringLiteral("mv_daily_stats"));
    auto *previewMvBtn = new PushButton(trText(QStringLiteral("预览 SQL")), mvCard);
    previewMvBtn->setObjectName(QStringLiteral("cloudDwPreviewMvBtn"));
    connect(previewMvBtn, &PushButton::clicked, this, [this] { previewMaterializedViewSql(); });
    mvExecBtn_ = new PushButton(trText(QStringLiteral("刷新物化视图")), mvCard);
    connect(mvExecBtn_, &PushButton::clicked, this, [this] { onExecuteRefreshMv(); });
    mvRow->addWidget(mvSchemaInput_);
    mvRow->addWidget(mvNameInput_, 1);
    mvRow->addWidget(previewMvBtn);
    mvRow->addWidget(mvExecBtn_);
    mvLayout->addLayout(mvRow);
    pageLayout->addWidget(mvCard);

    // Card 3: Redacted Export Wizard
    auto *exportCard = makeCard(container);
    auto *exportLayout = makeCardLayout(
        exportCard,
        engine_ == CloudDwDbaEngine::Redshift
            ? trText(QStringLiteral("安全脱敏导出向导（UNLOAD / IAM_ROLE 占位符）"))
            : (engine_ == CloudDwDbaEngine::BigQuery
                   ? trText(QStringLiteral("安全脱敏导出向导（EXPORT DATA）"))
                   : trText(QStringLiteral("安全脱敏导出向导（COPY 模板）"))));
    auto *exportForm = new QFormLayout();
    exportForm->setSpacing(8);
    exportSchemaInput_ = new TextInput(exportCard);
    exportSchemaInput_->setPlaceholderText(
        engine_ == CloudDwDbaEngine::BigQuery ? QStringLiteral("dataset") : QStringLiteral("public"));
    exportTableInput_ = new TextInput(exportCard);
    exportTableInput_->setPlaceholderText(QStringLiteral("orders"));
    exportUriInput_ = new TextInput(exportCard);
    exportUriInput_->setText(defaultExportUriForEngine(engine_));
    exportFormatSelect_ = new Select(exportCard);
    exportFormatSelect_->addItem(QStringLiteral("PARQUET"), QStringLiteral("PARQUET"));
    exportFormatSelect_->addItem(QStringLiteral("CSV"), QStringLiteral("CSV"));
    exportFormatSelect_->addItem(QStringLiteral("JSON"), QStringLiteral("JSON"));
    exportFormatSelect_->addItem(QStringLiteral("AVRO"), QStringLiteral("AVRO"));
    exportFormatSelect_->addItem(QStringLiteral("ORC"), QStringLiteral("ORC"));

    exportForm->addRow(
        engine_ == CloudDwDbaEngine::BigQuery
            ? trText(QStringLiteral("数据集："))
            : trText(QStringLiteral("Schema：")),
        exportSchemaInput_);
    exportForm->addRow(trText(QStringLiteral("表名：")), exportTableInput_);
    exportForm->addRow(trText(QStringLiteral("目标 URI：")), exportUriInput_);
    exportForm->addRow(trText(QStringLiteral("格式：")), exportFormatSelect_);
    exportLayout->addLayout(exportForm);

    auto *exportHint = new QLabel(
        trText(QStringLiteral("安全提示：生成的 SQL 仅使用 <IAM_ROLE> 或路径占位符，切勿写入真实 AK/SK、Token 或密码。")),
        exportCard);
    exportHint->setProperty("muted", true);
    exportHint->setWordWrap(true);
    exportLayout->addWidget(exportHint);

    auto *exportBtnRow = new QHBoxLayout();
    exportBtnRow->addStretch(1);
    auto *previewExportBtn = new PushButton(trText(QStringLiteral("生成导出 SQL")), exportCard);
    previewExportBtn->setObjectName(QStringLiteral("cloudDwPreviewExportBtn"));
    previewExportBtn->setProperty("primary", true);
    connect(previewExportBtn, &PushButton::clicked, this, [this] { previewExportSql(); });
    exportBtnRow->addWidget(previewExportBtn);
    exportLayout->addLayout(exportBtnRow);
    pageLayout->addWidget(exportCard);

    // Card 4: Hologres Table Group Templates
    auto *tgCard = makeCard(container);
    auto *tgLayout = makeCardLayout(
        tgCard, trText(QStringLiteral("Hologres Table Group SQL 模板")));
    auto *tgForm = new QFormLayout();
    tgForm->setSpacing(8);
    tgActionSelect_ = new Select(tgCard);
    tgActionSelect_->addItem(trText(QStringLiteral("查看属性（inspect）")), QStringLiteral("inspect"));
    tgActionSelect_->addItem(trText(QStringLiteral("创建（create）")), QStringLiteral("create"));
    tgActionSelect_->addItem(trText(QStringLiteral("迁移表（move）")), QStringLiteral("move"));
    tgActionSelect_->addItem(trText(QStringLiteral("调整分片（reshard）")), QStringLiteral("reshard"));
    tgNameInput_ = new TextInput(tgCard);
    tgNameInput_->setPlaceholderText(QStringLiteral("tg_analytics"));
    tgShardSpin_ = new NumberInput(tgCard);
    tgShardSpin_->setRange(1, 1024);
    tgShardSpin_->setValue(40);
    tgSchemaInput_ = new TextInput(tgCard);
    tgSchemaInput_->setPlaceholderText(QStringLiteral("public"));
    tgTableInput_ = new TextInput(tgCard);
    tgTableInput_->setPlaceholderText(QStringLiteral("orders"));

    tgForm->addRow(trText(QStringLiteral("操作：")), tgActionSelect_);
    tgForm->addRow(trText(QStringLiteral("Table Group：")), tgNameInput_);
    tgForm->addRow(trText(QStringLiteral("Shard 数量：")), tgShardSpin_);
    tgForm->addRow(trText(QStringLiteral("迁移表 Schema：")), tgSchemaInput_);
    tgForm->addRow(trText(QStringLiteral("迁移表名：")), tgTableInput_);
    tgLayout->addLayout(tgForm);

    auto *tgBtnRow = new QHBoxLayout();
    tgBtnRow->addStretch(1);
    auto *previewTgBtn = new PushButton(trText(QStringLiteral("预览 Table Group SQL")), tgCard);
    previewTgBtn->setObjectName(QStringLiteral("cloudDwPreviewTableGroupBtn"));
    connect(previewTgBtn, &PushButton::clicked, this, [this] { previewTableGroupSql(); });
    tgBtnRow->addWidget(previewTgBtn);
    tgLayout->addLayout(tgBtnRow);
    tgCard->setVisible(engine_ == CloudDwDbaEngine::Hologres);
    pageLayout->addWidget(tgCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CloudDwToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("cloudDwConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *CloudDwToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("cloudDwStatusLabel"));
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

void CloudDwToolsDialog::refreshThemeStyles() {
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

void CloudDwToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int CloudDwToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString CloudDwToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void CloudDwToolsDialog::setRegion(const QString &region) {
    if (jobRegionInput_)
        jobRegionInput_->setText(region);
    if (storageRegionInput_)
        storageRegionInput_->setText(region);
    if (lockRegionInput_)
        lockRegionInput_->setText(region);
}

void CloudDwToolsDialog::setCancelSessionId(const QString &pidOrJobId) {
    if (cancelSessionInput_)
        cancelSessionInput_->setText(pidOrJobId);
}

void CloudDwToolsDialog::setMaintenanceTarget(const QString &schema, const QString &table) {
    if (maintSchemaInput_)
        maintSchemaInput_->setText(schema);
    if (maintTableInput_)
        maintTableInput_->setText(table);
    if (mvSchemaInput_)
        mvSchemaInput_->setText(schema);
    if (mvNameInput_)
        mvNameInput_->setText(table);
}

void CloudDwToolsDialog::setExportFormValues(const QString &schema,
                                             const QString &table,
                                             const QString &targetUri,
                                             const QString &format) {
    if (exportSchemaInput_)
        exportSchemaInput_->setText(schema);
    if (exportTableInput_)
        exportTableInput_->setText(table);
    if (exportUriInput_)
        exportUriInput_->setText(targetUri);
    if (exportFormatSelect_) {
        const int idx = exportFormatSelect_->findData(format.trimmed().toUpper());
        if (idx >= 0)
            exportFormatSelect_->setCurrentIndex(idx);
    }
}

void CloudDwToolsDialog::setTableGroupFormValues(const QString &action,
                                                 const QString &groupName,
                                                 int shardCount,
                                                 const QString &schema,
                                                 const QString &table) {
    if (tgActionSelect_) {
        const int idx = tgActionSelect_->findData(action.trimmed().toLower());
        if (idx >= 0)
            tgActionSelect_->setCurrentIndex(idx);
    }
    if (tgNameInput_)
        tgNameInput_->setText(groupName);
    if (tgShardSpin_)
        tgShardSpin_->setValue(shardCount);
    if (tgSchemaInput_)
        tgSchemaInput_->setText(schema);
    if (tgTableInput_)
        tgTableInput_->setText(table);
}

void CloudDwToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void CloudDwToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void CloudDwToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void CloudDwToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, jobLoadBtn_, storageLoadBtn_,
        locksLoadBtn_, cancelSessionExecBtn_, vacuumExecBtn_,
        analyzeExecBtn_, mvExecBtn_
    };
    for (PushButton *btn : actionButtons) {
        if (!btn)
            continue;
        if (busy) {
            btn->setEnabled(false);
        } else {
            const bool bigQueryDisabled =
                engine_ == CloudDwDbaEngine::BigQuery &&
                (btn == cancelSessionExecBtn_ || btn == vacuumExecBtn_ || btn == analyzeExecBtn_);
            btn->setEnabled(!bigQueryDisabled);
        }
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void CloudDwToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void CloudDwToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<CloudDwToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<CloudDwToolsDialog> self(this);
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

void CloudDwToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void CloudDwToolsDialog::runSqlAction(const QString &taskLabel,
                                      const QString &sql,
                                      const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel,
                                                QPointer<CloudDwToolsDialog> self) {
        const QueryResult res = executeCloudDwDbaSql(prof, sql, cancel);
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

void CloudDwToolsDialog::runFetchSql(const QString &taskLabel,
                                     const QString &sqlComment,
                                     const QString &sql,
                                     int maxRows,
                                     std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const int boundedRows = std::max(1, std::min(maxRows, 500));
    const QueryLimits limits{boundedRows, 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel,
                               QPointer<CloudDwToolsDialog> self) mutable {
        const QueryResult res = executeCloudDwDbaSql(prof, sql, cancel, limits);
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

void CloudDwToolsDialog::previewSqlText(const QString &comment,
                                        const QString &sql,
                                        const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

void CloudDwToolsDialog::previewJobCostSql() {
    try {
        previewSqlText(trText(QStringLiteral("作业与扫描成本")),
                       buildCloudDwDbaJobCostSql(engine_, jobRegionInput_->text(), jobHoursSpin_->value(),
                                                 jobMinDurSpin_->value(), jobLimitSpin_->value()),
                       trText(QStringLiteral("已生成作业与扫描成本 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::previewTableStorageSql() {
    try {
        previewSqlText(trText(QStringLiteral("存储、分片与表膨胀")),
                       buildCloudDwDbaTableStorageSql(engine_, storageSchemaInput_->text(), storageTableInput_->text(),
                                                      storageRegionInput_->text(), storageLimitSpin_->value()),
                       trText(QStringLiteral("已生成表存储 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::previewLocksSql() {
    try {
        previewSqlText(trText(QStringLiteral("锁等待与活跃会话")),
                       buildCloudDwDbaLocksAndSessionsSql(engine_, lockRegionInput_->text(), lockLimitSpin_->value()),
                       trText(QStringLiteral("已生成锁等待与活跃会话 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::previewCancelSessionSql() {
    try {
        previewSqlText(trText(QStringLiteral("取消会话或作业")),
                       buildCloudDwDbaCancelSessionSql(engine_, cancelSessionInput_->text()),
                       trText(QStringLiteral("已生成取消命令预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::previewVacuumSql() {
    try {
        previewSqlText(QStringLiteral("VACUUM"),
                       buildCloudDwDbaVacuumSql(engine_, maintSchemaInput_->text(), maintTableInput_->text(),
                                                vacuumModeSelect_->currentData().toString()),
                       trText(QStringLiteral("已生成 VACUUM SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::previewAnalyzeSql() {
    try {
        previewSqlText(QStringLiteral("ANALYZE"),
                       buildCloudDwDbaAnalyzeSql(engine_, maintSchemaInput_->text(), maintTableInput_->text()),
                       trText(QStringLiteral("已生成 ANALYZE SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::previewExportSql() {
    try {
        previewSqlText(trText(QStringLiteral("脱敏导出模板")),
                       buildCloudDwDbaExportSql(engine_, exportSchemaInput_->text(), exportTableInput_->text(),
                                                exportUriInput_->text(), exportFormatSelect_->currentData().toString(),
                                                QStringLiteral("<IAM_ROLE>")),
                       trText(QStringLiteral("已生成脱敏导出 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::previewMaterializedViewSql() {
    try {
        previewSqlText(trText(QStringLiteral("刷新物化视图")),
                       buildCloudDwDbaMaterializedViewSql(engine_, mvSchemaInput_->text(), mvNameInput_->text()),
                       trText(QStringLiteral("已生成物化视图刷新 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::previewTableGroupSql() {
    try {
        previewSqlText(QStringLiteral("Hologres Table Group"),
                       buildCloudDwDbaHologresTableGroupSql(tgActionSelect_->currentData().toString(),
                                                            tgNameInput_->text(), tgShardSpin_->value(),
                                                            tgSchemaInput_->text(), tgTableInput_->text()),
                       trText(QStringLiteral("已生成 Table Group SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::onRefreshStatus() {
    onLoadJobCost();
}

void CloudDwToolsDialog::onLoadJobCost() {
    try {
        const int limit = jobLimitSpin_->value();
        const QString sql = buildCloudDwDbaJobCostSql(
            engine_, jobRegionInput_->text(), jobHoursSpin_->value(), jobMinDurSpin_->value(), limit);
        runFetchSql(trText(QStringLiteral("正在查询作业与扫描成本")),
                    trText(QStringLiteral("作业与扫描成本")),
                    sql,
                    limit,
                    [this](const QueryResult &res) {
                        const auto rows = parseCloudDwDbaJobCost(engine_, res);
                        populateJobCostTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 条作业记录")).arg(int(rows.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::onLoadTableStorage() {
    try {
        const int limit = storageLimitSpin_->value();
        const QString sql = buildCloudDwDbaTableStorageSql(
            engine_, storageSchemaInput_->text(), storageTableInput_->text(),
            storageRegionInput_->text(), limit);
        runFetchSql(trText(QStringLiteral("正在查询表存储与分片状态")),
                    trText(QStringLiteral("表存储与分片状态")),
                    sql,
                    limit,
                    [this](const QueryResult &res) {
                        const auto rows = parseCloudDwDbaTableStorage(engine_, res);
                        populateStorageTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 张表存储信息")).arg(int(rows.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::onLoadLocksAndSessions() {
    try {
        const int limit = lockLimitSpin_->value();
        const QString sql = buildCloudDwDbaLocksAndSessionsSql(
            engine_, lockRegionInput_->text(), limit);
        runFetchSql(trText(QStringLiteral("正在查询锁等待与活跃会话")),
                    trText(QStringLiteral("锁等待与活跃会话")),
                    sql,
                    limit,
                    [this](const QueryResult &res) {
                        lockEntries_ = parseCloudDwDbaLocksAndSessions(engine_, res);
                        populateLocksTable(lockEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 条会话 / 锁记录")).arg(int(lockEntries_.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::onFillCancelFromSelected() {
    const int row = locksTable_ ? locksTable_->currentRow() : -1;
    if (row >= 0 && row < int(lockEntries_.size())) {
        cancelSessionInput_->setText(lockEntries_.at(row).pidOrJobId);
        setStatusMessage(trText(QStringLiteral("已从选中会话填充 ID")));
        return;
    }
    setStatusMessage(trText(QStringLiteral("请先在会话表中选择一条记录")), QStringLiteral("warning"));
}

void CloudDwToolsDialog::onExecuteCancelSession() {
    try {
        const QString sql = buildCloudDwDbaCancelSessionSql(engine_, cancelSessionInput_->text());
        runSqlAction(trText(QStringLiteral("正在取消会话")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::onExecuteVacuum() {
    try {
        const QString sql = buildCloudDwDbaVacuumSql(
            engine_, maintSchemaInput_->text(), maintTableInput_->text(),
            vacuumModeSelect_->currentData().toString());
        runSqlAction(trText(QStringLiteral("正在执行 VACUUM")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::onExecuteAnalyze() {
    try {
        const QString sql = buildCloudDwDbaAnalyzeSql(
            engine_, maintSchemaInput_->text(), maintTableInput_->text());
        runSqlAction(trText(QStringLiteral("正在执行 ANALYZE")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::onExecuteRefreshMv() {
    try {
        const QString sql = buildCloudDwDbaMaterializedViewSql(
            engine_, mvSchemaInput_->text(), mvNameInput_->text());
        runSqlAction(trText(QStringLiteral("正在刷新物化视图")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CloudDwToolsDialog::populateJobCostTable(const QVector<CloudDwDbaJobCostInfo> &items) {
    jobCostTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, rA, rA, rA, rA, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(jobCostTable_, r, QStringList{
            it.jobOrQueryId, it.user, it.state, fixedText(it.durationMs, 1),
            formatBytes(it.totalBytesProcessed), formatBytes(it.totalBytesBilled),
            numText(it.slotMsOrCpuMs), it.startTime, it.query.simplified().left(160)}, aligns);
    }
}

void CloudDwToolsDialog::populateStorageTable(const QVector<CloudDwDbaTableStorageInfo> &items) {
    storageTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, rA, rA, rA, rA, rA, rA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(storageTable_, r, QStringList{
            it.schemaName, it.tableName, numText(it.rowCount), formatBytes(it.totalBytes),
            formatBytes(it.activeOrHotBytes), formatBytes(it.longTermOrColdBytes),
            QStringLiteral("%1%").arg(fixedText(it.bloatOrUnsortedPct, 1)),
            numText(it.shardCount), it.distOrOrientation}, aligns);
    }
}

void CloudDwToolsDialog::populateLocksTable(const QVector<CloudDwDbaLockSessionInfo> &items) {
    locksTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, lA, lA, Qt::AlignCenter, Qt::AlignCenter, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        const QString grantedText = it.granted ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
        setRowValues(locksTable_, r, QStringList{
            it.pidOrJobId, it.user, it.database, it.objectName, it.lockModeOrType,
            it.statusOrState, grantedText, it.waitDetail, it.startedAt}, aligns);
    }
}

} // namespace quesail::ui
