// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "opengauss_cluster_pages.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sftp_sync_ops.hpp"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QClipboard>
#include <QFileDialog>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMetaObject>
#include <QSaveFile>
#include <QScrollArea>
#include <QSet>
#include <QSplitter>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <thread>

namespace quesail::ui {
namespace {

QString fmtBytes(qint64 bytes) {
    if (bytes < 0) return QStringLiteral("-");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024) return QStringLiteral("%1 KB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024 * 1024) return QStringLiteral("%1 MB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    return QStringLiteral("%1 GB").arg(double(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QTableWidgetItem *roItem(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

void setRowCells(QTableWidget *table, int row, const QStringList &vals) {
    for (int c = 0; c < int(vals.size()) && c < table->columnCount(); ++c)
        table->setItem(row, c, roItem(vals.at(c)));
}

void polishPanels(const QVector<QFrame *> &cards, const QVector<QFrame *> &flatPanels = {}) {
    for (QFrame *card : cards) {
        if (!card) continue;
        styleCardPanel(card);
        if (auto *st = card->style()) {
            st->unpolish(card);
            st->polish(card);
        }
        card->update();
    }
    for (QFrame *panel : flatPanels) {
        if (!panel) continue;
        styleFlatPanel(panel);
        if (auto *st = panel->style()) {
            st->unpolish(panel);
            st->polish(panel);
        }
        panel->update();
    }
}

struct MonitorBatchResult {
    OpenGaussNodeRoleInfo role;
    QVector<OpenGaussClusterMember> members;
    OpenGaussOsSummary os;
    QVector<OpenGaussFileIoStat> ioStats;
    QVector<OpenGaussStorageEntry> storage;
    QVector<OpenGaussPartitionTableSummary> partitions;
    QStringList warnings;
    QString fatalError;
    bool cancelled = false;
};

} // namespace

// ===========================================================================
// OpenGaussClusterMonitorPage
// ===========================================================================

OpenGaussClusterMonitorPage::OpenGaussClusterMonitorPage(
    const ConnectionProfile &profile,
    std::function<void(const QString &)> logCallback,
    std::function<void(const OpenGaussNodeRoleInfo &)> onRoleUpdated,
    std::function<void(const QVector<OpenGaussClusterMember> &)> onMembersUpdated,
    QWidget *parent)
    : QWidget(parent),
      profile_(profile),
      log_(std::move(logCallback)),
      onRoleUpdated_(std::move(onRoleUpdated)),
      onMembersUpdated_(std::move(onMembersUpdated)),
      autoTimer_(new QTimer(this)) {
    buildUi();
    connect(autoTimer_, &QTimer::timeout, this, [this] { refreshAll(); });
}

OpenGaussClusterMonitorPage::~OpenGaussClusterMonitorPage() {
    if (autoTimer_) autoTimer_->stop();
    if (cancel_) cancel_->store(true);
}

OpenGaussClusterMonitorPage::KpiRefs OpenGaussClusterMonitorPage::makeKpiCard(
    const QString &titleText, QWidget *parent) {
    KpiRefs r;
    r.card = new QFrame(parent);
    styleCardPanel(r.card);
    cards_.push_back(r.card);
    auto *lay = new QVBoxLayout(r.card);
    lay->setContentsMargins(12, 10, 12, 10);
    lay->setSpacing(2);
    r.title = new QLabel(titleText, r.card);
    r.title->setProperty("muted", true);
    r.value = new QLabel(QStringLiteral("—"), r.card);
    r.value->setProperty("i18nSkip", true);
    applyRelativeFont(r.value, 2, true);
    r.sub = new QLabel(QString{}, r.card);
    r.sub->setProperty("muted", true);
    r.sub->setProperty("i18nSkip", true);
    lay->addWidget(r.title);
    lay->addWidget(r.value);
    lay->addWidget(r.sub);
    return r;
}

QTableWidget *OpenGaussClusterMonitorPage::makeTable(const QStringList &headers,
                                                     const QVector<int> &widths,
                                                     QWidget *parent) {
    auto *t = new QTableWidget(0, int(headers.size()), parent);
    t->setHorizontalHeaderLabels(headers);
    t->verticalHeader()->setVisible(false);
    t->setAlternatingRowColors(true);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < t->columnCount(); ++i)
        t->setColumnWidth(i, widths.at(i));
    return t;
}

void OpenGaussClusterMonitorPage::buildUi() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 4, 0);
    outer->setSpacing(10);

    // Top control bar
    auto *barCard = new QFrame(this);
    styleCardPanel(barCard);
    cards_.push_back(barCard);
    auto *bar = new QHBoxLayout(barCard);
    bar->setContentsMargins(12, 8, 12, 8);
    bar->setSpacing(8);

    refreshBtn_ = new PushButton(trText(QStringLiteral("刷新监控")), barCard);
    refreshBtn_->setObjectName(QStringLiteral("ogClusterRefreshBtn"));
    refreshBtn_->setProperty("primary", true);
    connect(refreshBtn_, &PushButton::clicked, this, [this] { refreshAll(); });
    bar->addWidget(refreshBtn_);

    auto *previewBtn = new PushButton(trText(QStringLiteral("预览监控 SQL")), barCard);
    connect(previewBtn, &PushButton::clicked, this, [this] {
        if (!log_) return;
        log_(QStringLiteral("-- Node Role\n") + buildOpenGaussNodeRoleSql() +
             QStringLiteral("\n-- Topology\n") + buildOpenGaussClusterTopologySql() +
             QStringLiteral("\n-- OS Runtime\n") + buildOpenGaussOsRuntimeSql() +
             QStringLiteral("\n-- File IO\n") + buildOpenGaussFileIoStatSql() +
             QStringLiteral("\n-- Storage\n") + buildOpenGaussStorageUsageSql() +
             QStringLiteral("\n-- SSH Linux Probe\n") + linuxTelemetryProbeCommand());
    });
    bar->addWidget(previewBtn);

    auto *autoLabel = new QLabel(trText(QStringLiteral("自动刷新")), barCard);
    autoLabel->setProperty("muted", true);
    bar->addWidget(autoLabel);

    intervalSelect_ = new Select(barCard);
    intervalSelect_->addItem(trText(QStringLiteral("关闭")), 0);
    intervalSelect_->addItem(trText(QStringLiteral("5 秒")), 5000);
    intervalSelect_->addItem(trText(QStringLiteral("10 秒")), 10000);
    intervalSelect_->addItem(trText(QStringLiteral("30 秒")), 30000);
    connect(intervalSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) { onAutoIntervalChanged(idx); });
    bar->addWidget(intervalSelect_);

    statusLabel_ = new QLabel(trText(QStringLiteral("就绪")), barCard);
    statusLabel_->setProperty("muted", true);
    bar->addStretch(1);
    bar->addWidget(statusLabel_);
    outer->addWidget(barCard);

    // KPI row
    auto *kpiRow = new QHBoxLayout();
    kpiRow->setSpacing(8);
    kpiRole_ = makeKpiCard(trText(QStringLiteral("节点角色")), this);
    kpiCpu_ = makeKpiCard(trText(QStringLiteral("CPU 使用率")), this);
    kpiMem_ = makeKpiCard(trText(QStringLiteral("物理内存 / 负载")), this);
    kpiStorage_ = makeKpiCard(trText(QStringLiteral("库与表空间占用")), this);
    kpiRepl_ = makeKpiCard(trText(QStringLiteral("复制成员数")), this);
    for (const auto *k : {&kpiRole_, &kpiCpu_, &kpiMem_, &kpiStorage_, &kpiRepl_})
        kpiRow->addWidget(k->card, 1);
    outer->addLayout(kpiRow);

    // Topology card
    auto *topoCard = new QFrame(this);
    styleCardPanel(topoCard);
    cards_.push_back(topoCard);
    auto *topoLay = new QVBoxLayout(topoCard);
    topoLay->setContentsMargins(12, 10, 12, 10);
    topoLay->setSpacing(6);
    auto *topoTitle = new QLabel(trText(QStringLiteral("集群拓扑与主备复制状态")), topoCard);
    applyRelativeFont(topoTitle, 1, true);
    topoLay->addWidget(topoTitle);
    topologyTable_ = makeTable(
        QStringList{trText(QStringLiteral("节点")), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("同步模式")),
                    trText(QStringLiteral("本机地址")), trText(QStringLiteral("对端地址")),
                    trText(QStringLiteral("发送 LSN / 回放 LSN"))},
        QVector<int>{120, 90, 86, 86, 135, 135, 180}, topoCard);
    topologyTable_->setMaximumHeight(165);
    topoLay->addWidget(topologyTable_);
    outer->addWidget(topoCard);

    // Detail tabs card
    auto *detailCard = new QFrame(this);
    styleCardPanel(detailCard);
    cards_.push_back(detailCard);
    auto *detailLay = new QVBoxLayout(detailCard);
    detailLay->setContentsMargins(12, 10, 12, 10);
    detailTabs_ = new QTabWidget(detailCard);

    osTable_ = makeTable(
        QStringList{trText(QStringLiteral("指标")), trText(QStringLiteral("类别")),
                    trText(QStringLiteral("值")), trText(QStringLiteral("说明"))},
        QVector<int>{200, 80, 140, 260}, detailTabs_);
    detailTabs_->addTab(osTable_, trText(QStringLiteral("OS 运行指标")));

    ioTable_ = makeTable(
        QStringList{trText(QStringLiteral("文件/表")), trText(QStringLiteral("读次数")),
                    trText(QStringLiteral("写次数")), trText(QStringLiteral("平均读(ms)")),
                    trText(QStringLiteral("平均写(ms)")), trText(QStringLiteral("读流量")),
                    trText(QStringLiteral("写流量"))},
        QVector<int>{210, 85, 85, 92, 92, 100, 100}, detailTabs_);
    detailTabs_->addTab(ioTable_, trText(QStringLiteral("文件 IO 统计")));

    storageTable_ = makeTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("大小")), trText(QStringLiteral("路径"))},
        QVector<int>{180, 100, 110, 280}, detailTabs_);
    detailTabs_->addTab(storageTable_, trText(QStringLiteral("库与表空间容量")));

    partTable_ = makeTable(
        QStringList{trText(QStringLiteral("Schema")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("分区策略")), trText(QStringLiteral("分区数")),
                    trText(QStringLiteral("分布键")), trText(QStringLiteral("大小"))},
        QVector<int>{120, 180, 90, 72, 140, 100}, detailTabs_);
    detailTabs_->addTab(partTable_, trText(QStringLiteral("分区表概览")));

    detailLay->addWidget(detailTabs_);
    outer->addWidget(detailCard, 1);
}

void OpenGaussClusterMonitorPage::onAutoIntervalChanged(int index) {
    if (!intervalSelect_ || !autoTimer_) return;
    const int ms = intervalSelect_->itemData(index).toInt();
    if (ms <= 0) {
        autoTimer_->stop();
    } else {
        consecutiveErrors_ = 0;
        autoTimer_->start(ms);
    }
}

void OpenGaussClusterMonitorPage::refreshAll() {
    if (busy_) return;
    busy_ = true;
    refreshBtn_->setEnabled(false);
    statusLabel_->setText(trText(QStringLiteral("正在采集集群指标")));
    cancel_ = cancellation();
    const Cancellation tok = cancel_;
    const ConnectionProfile prof = profile_;
    QPointer<OpenGaussClusterMonitorPage> self(this);

    std::thread([self, prof, tok] {
        MonitorBatchResult batch;
        QString err;
        batch.role = fetchOpenGaussNodeRole(prof, tok, &err);
        if (!err.isEmpty()) batch.warnings << err;
        if (tok->load()) {
            batch.cancelled = true;
        } else {
            err.clear();
            batch.members = fetchOpenGaussClusterMembers(prof, tok, &err);
            if (!err.isEmpty()) batch.warnings << err;
            err.clear();
            batch.os = fetchOpenGaussOsSummary(prof, tok, &err);
            if (!err.isEmpty()) batch.warnings << err;
            err.clear();
            batch.ioStats = fetchOpenGaussFileIoStats(prof, 100, tok, &err);
            if (!err.isEmpty()) batch.warnings << err;
            err.clear();
            batch.storage = fetchOpenGaussStorageUsage(prof, tok, &err);
            if (!err.isEmpty()) batch.warnings << err;
            err.clear();
            batch.partitions = fetchOpenGaussPartitionSummary(prof, 200, tok, &err);
            if (!err.isEmpty()) batch.warnings << err;
        }
        if (batch.role.role == QLatin1String("Unknown") && batch.members.isEmpty() &&
            batch.os.metrics.isEmpty() && batch.storage.isEmpty() && !batch.warnings.isEmpty()) {
            batch.fatalError = batch.warnings.first();
        }
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, batch = std::move(batch)]() mutable {
            if (self.isNull()) return;
            self->busy_ = false;
            self->refreshBtn_->setEnabled(true);
            if (batch.cancelled) {
                self->statusLabel_->setText(trText(QStringLiteral("已停止")));
                return;
            }
            if (!batch.fatalError.isEmpty()) {
                ++self->consecutiveErrors_;
                self->statusLabel_->setText(batch.fatalError);
                if (shouldPauseMonitorAutoRefresh(true, batch.fatalError, self->consecutiveErrors_)) {
                    self->autoTimer_->stop();
                    self->intervalSelect_->setCurrentIndex(0);
                    self->statusLabel_->setText(
                        trText(QStringLiteral("监控已自动暂停：%1")).arg(batch.fatalError));
                }
                return;
            }
            self->consecutiveErrors_ = 0;
            self->kpiRole_.value->setText(batch.role.role);
            self->kpiRole_.sub->setText(batch.role.sqlCompatibility.isEmpty()
                ? batch.role.database
                : trText(QStringLiteral("兼容模式 %1")).arg(batch.role.sqlCompatibility));
            self->kpiCpu_.value->setText(batch.os.cpuBusyPct >= 0.0
                ? QStringLiteral("%1%").arg(batch.os.cpuBusyPct, 0, 'f', 1)
                : QStringLiteral("—"));
            self->kpiCpu_.sub->setText(batch.os.ioWaitPct >= 0.0
                ? trText(QStringLiteral("IO 等待 %1% · %2 核")).arg(batch.os.ioWaitPct, 0, 'f', 1).arg(batch.os.cpuCount)
                : QStringLiteral("—"));
            self->kpiMem_.value->setText(batch.os.physicalMemGb >= 0.0
                ? QStringLiteral("%1 GB").arg(batch.os.physicalMemGb, 0, 'f', 1)
                : QStringLiteral("—"));
            self->kpiMem_.sub->setText(batch.os.loadAvg >= 0.0
                ? trText(QStringLiteral("负载 %1")).arg(batch.os.loadAvg, 0, 'f', 2)
                : QStringLiteral("—"));
            qint64 totalBytes = 0;
            for (const auto &s : batch.storage)
                if (s.kind == QLatin1String("Database")) totalBytes += s.sizeBytes;
            self->kpiStorage_.value->setText(fmtBytes(totalBytes));
            self->kpiStorage_.sub->setText(trText(QStringLiteral("%1 项对象")).arg(batch.storage.size()));
            self->kpiRepl_.value->setText(QString::number(int(batch.members.size())));
            self->kpiRepl_.sub->setText(batch.members.isEmpty()
                ? trText(QStringLiteral("单节点")) : batch.members.first().syncState);

            self->populateTopology(batch.members);
            self->populateOsMetrics(batch.os);
            self->populateFileIo(batch.ioStats);
            self->populateStorage(batch.storage);
            self->populatePartitions(batch.partitions);
            self->statusLabel_->setText(batch.warnings.isEmpty()
                ? trText(QStringLiteral("监控已刷新"))
                : trText(QStringLiteral("已刷新（%1 项视图受限）")).arg(batch.warnings.size()));
            if (self->onRoleUpdated_) self->onRoleUpdated_(batch.role);
            if (self->onMembersUpdated_) self->onMembersUpdated_(batch.members);
        }, Qt::QueuedConnection);
    }).detach();
}

void OpenGaussClusterMonitorPage::populateTopology(const QVector<OpenGaussClusterMember> &members) {
    topologyTable_->setRowCount(int(members.size()));
    for (int r = 0; r < int(members.size()); ++r) {
        const auto &m = members.at(r);
        const QString lsn = (m.senderLsn.isEmpty() && m.replayLsn.isEmpty())
            ? QStringLiteral("-") : (m.senderLsn + QStringLiteral(" / ") + m.replayLsn);
        setRowCells(topologyTable_, r, QStringList{m.nodeName, m.role, m.dbState, m.syncState, m.localAddr, m.peerAddr, lsn});
    }
}

void OpenGaussClusterMonitorPage::populateOsMetrics(const OpenGaussOsSummary &summary) {
    osTable_->setRowCount(int(summary.metrics.size()));
    for (int r = 0; r < int(summary.metrics.size()); ++r) {
        const auto &m = summary.metrics.at(r);
        setRowCells(osTable_, r, QStringList{m.name, m.category, m.value, m.comments});
    }
}

void OpenGaussClusterMonitorPage::populateFileIo(const QVector<OpenGaussFileIoStat> &stats) {
    ioTable_->setRowCount(int(stats.size()));
    for (int r = 0; r < int(stats.size()); ++r) {
        const auto &s = stats.at(r);
        setRowCells(ioTable_, r, QStringList{
            s.fileName, QString::number(s.phyrds), QString::number(s.phywrts),
            QString::number(s.avgReadMs, 'f', 2), QString::number(s.avgWriteMs, 'f', 2),
            fmtBytes(s.readBytes), fmtBytes(s.writeBytes)});
    }
}

void OpenGaussClusterMonitorPage::populateStorage(const QVector<OpenGaussStorageEntry> &entries) {
    storageTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowCells(storageTable_, r, QStringList{e.name, e.kind, e.sizePretty, e.location});
    }
}

void OpenGaussClusterMonitorPage::populatePartitions(const QVector<OpenGaussPartitionTableSummary> &parts) {
    partTable_->setRowCount(int(parts.size()));
    for (int r = 0; r < int(parts.size()); ++r) {
        const auto &p = parts.at(r);
        const QString dist = p.distributionType.isEmpty()
            ? QStringLiteral("-") : (p.distributionType + (p.distributionColumns.isEmpty() ? QString{} : (QStringLiteral("(") + p.distributionColumns + QLatin1Char(')'))));
        setRowCells(partTable_, r, QStringList{p.schema, p.tableName, p.strategy, QString::number(p.partitionCount), dist, p.sizePretty});
    }
}

void OpenGaussClusterMonitorPage::refreshThemeStyles() {
    polishPanels(cards_);
}

// ===========================================================================
// ClusterSqlBroadcastPage
// ===========================================================================

ClusterSqlBroadcastPage::ClusterSqlBroadcastPage(
    const ConnectionProfile &profile,
    std::function<void(const QString &)> logCallback,
    QWidget *parent)
    : QWidget(parent), profile_(profile), log_(std::move(logCallback)) {
    targets_ = resolveClusterTargetsFromProfile(profile_);
    buildUi();
    reloadTargetsTable();
}

ClusterSqlBroadcastPage::~ClusterSqlBroadcastPage() {
    if (cancel_) cancel_->store(true);
}

QTableWidget *ClusterSqlBroadcastPage::makeTable(const QStringList &headers,
                                                 const QVector<int> &widths,
                                                 QWidget *parent) {
    auto *t = new QTableWidget(0, int(headers.size()), parent);
    t->setHorizontalHeaderLabels(headers);
    t->verticalHeader()->setVisible(false);
    t->setAlternatingRowColors(true);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < t->columnCount(); ++i)
        t->setColumnWidth(i, widths.at(i));
    return t;
}

void ClusterSqlBroadcastPage::buildUi() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 4, 0);
    outer->setSpacing(8);

    auto *topSplitter = new QSplitter(Qt::Horizontal, this);
    topSplitter->setChildrenCollapsible(false);

    // Left: target nodes panel (flat inside QSplitter)
    auto *nodeCard = new QFrame(topSplitter);
    styleFlatPanel(nodeCard);
    cards_.push_back(nodeCard);
    auto *nodeLay = new QVBoxLayout(nodeCard);
    nodeLay->setContentsMargins(10, 8, 10, 8);
    nodeLay->setSpacing(6);

    auto *nodeBtnRow = new QHBoxLayout();
    auto *addBtn = new PushButton(trText(QStringLiteral("添加节点")), nodeCard);
    connect(addBtn, &PushButton::clicked, this, [this] { onAddTarget(); });
    auto *rmBtn = new PushButton(trText(QStringLiteral("移除")), nodeCard);
    connect(rmBtn, &PushButton::clicked, this, [this] { onRemoveSelectedTarget(); });
    auto *allBtn = new PushButton(trText(QStringLiteral("全选")), nodeCard);
    connect(allBtn, &PushButton::clicked, this, [this] { onToggleAllTargets(true); });
    nodeBtnRow->addWidget(addBtn);
    nodeBtnRow->addWidget(rmBtn);
    nodeBtnRow->addWidget(allBtn);
    nodeBtnRow->addStretch(1);
    nodeLay->addLayout(nodeBtnRow);

    targetsTable_ = makeTable(
        QStringList{trText(QStringLiteral("启用")), trText(QStringLiteral("节点")),
                    trText(QStringLiteral("地址")), trText(QStringLiteral("角色"))},
        QVector<int>{46, 105, 130, 80}, nodeCard);
    nodeLay->addWidget(targetsTable_, 1);

    // Right: SQL editor & presets panel (flat inside QSplitter)
    auto *sqlCard = new QFrame(topSplitter);
    styleFlatPanel(sqlCard);
    cards_.push_back(sqlCard);
    auto *sqlLay = new QVBoxLayout(sqlCard);
    sqlLay->setContentsMargins(10, 8, 10, 8);
    sqlLay->setSpacing(6);

    auto *presetRow = new QHBoxLayout();
    auto addPreset = [&](const QString &label, const QString &sql) {
        auto *btn = new PushButton(label, sqlCard);
        connect(btn, &PushButton::clicked, this, [this, sql] { sqlEditor_->setPlainText(sql); });
        presetRow->addWidget(btn);
    };
    addPreset(trText(QStringLiteral("角色状态")), buildOpenGaussNodeRoleSql());
    addPreset(trText(QStringLiteral("活跃连接")),
              QStringLiteral("SELECT state, COUNT(*) AS cnt FROM pg_stat_activity GROUP BY state ORDER BY cnt DESC;"));
    addPreset(trText(QStringLiteral("关键参数")),
              QStringLiteral("SELECT name, setting FROM pg_settings WHERE name IN ('max_connections','shared_buffers','work_mem','hot_standby','sql_compatibility') ORDER BY name;"));
    presetRow->addStretch(1);
    sqlLay->addLayout(presetRow);

    sqlEditor_ = new SqlEditor(sqlCard);
    sqlEditor_->setObjectName(QStringLiteral("ogBroadcastSqlEditor"));
    sqlEditor_->setPlainText(buildOpenGaussNodeRoleSql());
    sqlEditor_->setMinimumHeight(96);
    sqlLay->addWidget(sqlEditor_, 1);

    auto *actRow = new QHBoxLayout();
    runBtn_ = new PushButton(trText(QStringLiteral("并发执行")), sqlCard);
    runBtn_->setObjectName(QStringLiteral("ogBroadcastRunBtn"));
    runBtn_->setProperty("primary", true);
    connect(runBtn_, &PushButton::clicked, this, [this] { onExecuteBroadcast(); });
    stopBtn_ = new PushButton(trText(QStringLiteral("停止")), sqlCard);
    stopBtn_->setEnabled(false);
    connect(stopBtn_, &PushButton::clicked, this, [this] { onStopBroadcast(); });
    exportBtn_ = new PushButton(trText(QStringLiteral("导出 CSV")), sqlCard);
    connect(exportBtn_, &PushButton::clicked, this, [this] { onExportCsv(); });
    summaryLabel_ = new QLabel(trText(QStringLiteral("就绪")), sqlCard);
    summaryLabel_->setProperty("muted", true);
    actRow->addWidget(runBtn_);
    actRow->addWidget(stopBtn_);
    actRow->addWidget(exportBtn_);
    actRow->addStretch(1);
    actRow->addWidget(summaryLabel_);
    sqlLay->addLayout(actRow);

    topSplitter->addWidget(nodeCard);
    topSplitter->addWidget(sqlCard);
    topSplitter->setSizes(QList<int>{340, 480});

    // Bottom: results panel (flat inside QSplitter)
    auto *resCard = new QFrame(this);
    styleFlatPanel(resCard);
    cards_.push_back(resCard);
    auto *resLay = new QVBoxLayout(resCard);
    resLay->setContentsMargins(10, 8, 10, 8);
    resultTabs_ = new QTabWidget(resCard);

    auto *summarySplit = new QSplitter(Qt::Vertical, resultTabs_);
    summarySplit->setChildrenCollapsible(false);
    outcomeTable_ = makeTable(
        QStringList{trText(QStringLiteral("节点")), trText(QStringLiteral("地址")),
                    trText(QStringLiteral("角色")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("耗时(ms)")), trText(QStringLiteral("行数")),
                    trText(QStringLiteral("摘要/错误"))},
        QVector<int>{120, 130, 80, 70, 78, 60, 220}, summarySplit);
    connect(outcomeTable_, &QTableWidget::currentCellChanged,
            this, [this](int row, int, int, int) { showNodeDetail(row); });
    detailTable_ = makeTable(QStringList{trText(QStringLiteral("结果"))}, QVector<int>{200}, summarySplit);
    summarySplit->addWidget(outcomeTable_);
    summarySplit->addWidget(detailTable_);
    summarySplit->setSizes(QList<int>{130, 130});
    resultTabs_->addTab(summarySplit, trText(QStringLiteral("节点汇总")));

    mergedTable_ = makeTable(QStringList{trText(QStringLiteral("节点"))}, QVector<int>{160}, resultTabs_);
    resultTabs_->addTab(mergedTable_, trText(QStringLiteral("跨节点合并")));

    resLay->addWidget(resultTabs_);

    auto *vSplit = new QSplitter(Qt::Vertical, this);
    vSplit->setChildrenCollapsible(false);
    vSplit->addWidget(topSplitter);
    vSplit->addWidget(resCard);
    vSplit->setSizes(QList<int>{240, 280});
    outer->addWidget(vSplit, 1);
}

int ClusterSqlBroadcastPage::targetCount() const {
    return int(targets_.size());
}

void ClusterSqlBroadcastPage::reloadTargetsTable() {
    targetsTable_->setRowCount(int(targets_.size()));
    for (int r = 0; r < int(targets_.size()); ++r) {
        const auto &t = targets_.at(r);
        auto *chk = new QTableWidgetItem();
        chk->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        chk->setCheckState(Qt::Checked);
        targetsTable_->setItem(r, 0, chk);
        targetsTable_->setItem(r, 1, roItem(t.label));
        targetsTable_->setItem(r, 2, roItem(t.host + QLatin1Char(':') + QString::number(t.port)));
        targetsTable_->setItem(r, 3, roItem(t.role));
    }
}

void ClusterSqlBroadcastPage::mergeDiscoveredMembers(const QVector<OpenGaussClusterMember> &members) {
    if (members.isEmpty()) return;
    QSet<QString> existing;
    for (const auto &t : targets_)
        existing.insert(t.host.toLower() + QLatin1Char(':') + QString::number(t.port));
    const auto discovered = resolveClusterTargetsFromProfile(profile_, members);
    bool changed = false;
    for (const auto &t : discovered) {
        const QString key = t.host.toLower() + QLatin1Char(':') + QString::number(t.port);
        if (!existing.contains(key)) {
            targets_.push_back(t);
            existing.insert(key);
            changed = true;
        }
    }
    if (changed) reloadTargetsTable();
}

void ClusterSqlBroadcastPage::onAddTarget() {
    bool ok = false;
    const QString text = QInputDialog::getText(
        this, trText(QStringLiteral("添加集群节点")),
        trText(QStringLiteral("请输入节点地址 (host:port)：")), QLineEdit::Normal, {}, &ok).trimmed();
    if (!ok || text.isEmpty()) return;
    ConnectionProfile copy = profile_;
    copy.host = text;
    copy.jdbcConnectionUrl.clear();
    const auto added = resolveClusterTargetsFromProfile(copy);
    for (const auto &t : added)
        targets_.push_back(t);
    reloadTargetsTable();
}

void ClusterSqlBroadcastPage::onRemoveSelectedTarget() {
    const int row = targetsTable_->currentRow();
    if (row >= 0 && row < int(targets_.size())) {
        targets_.removeAt(row);
        reloadTargetsTable();
    }
}

void ClusterSqlBroadcastPage::onToggleAllTargets(bool checked) {
    for (int r = 0; r < targetsTable_->rowCount(); ++r) {
        if (auto *item = targetsTable_->item(r, 0))
            item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    }
}

void ClusterSqlBroadcastPage::onExecuteBroadcast() {
    if (busy_) return;
    const QString sql = sqlEditor_->toPlainText().trimmed();
    if (sql.isEmpty()) return;
    QVector<ClusterSqlTarget> selected;
    for (int r = 0; r < targetsTable_->rowCount() && r < int(targets_.size()); ++r) {
        if (targetsTable_->item(r, 0) && targetsTable_->item(r, 0)->checkState() == Qt::Checked)
            selected.push_back(targets_.at(r));
    }
    if (selected.isEmpty()) {
        summaryLabel_->setText(trText(QStringLiteral("请至少勾选一个节点")));
        return;
    }
    if (log_) log_(QStringLiteral("-- Cluster Broadcast (%1 nodes)\n%2").arg(selected.size()).arg(sql));
    busy_ = true;
    runBtn_->setEnabled(false);
    stopBtn_->setEnabled(true);
    summaryLabel_->setText(trText(QStringLiteral("正在向 %1 个节点并发执行")).arg(selected.size()));
    cancel_ = cancellation();
    const Cancellation tok = cancel_;
    QPointer<ClusterSqlBroadcastPage> self(this);

    std::thread([self, selected, sql, tok] {
        const auto res = executeClusterSqlBroadcast(selected, sql, tok, 4);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res] {
            if (self.isNull()) return;
            self->busy_ = false;
            self->runBtn_->setEnabled(true);
            self->stopBtn_->setEnabled(false);
            self->lastResult_ = res;
            self->populateResults(res);
            self->summaryLabel_->setText(
                trText(QStringLiteral("成功 %1 / 失败 %2 · %3 ms"))
                    .arg(res.succeededCount).arg(res.failedCount).arg(res.totalDurationMs));
        }, Qt::QueuedConnection);
    }).detach();
}

void ClusterSqlBroadcastPage::onStopBroadcast() {
    if (cancel_) cancel_->store(true);
}

void ClusterSqlBroadcastPage::onExportCsv() {
    if (lastResult_.outcomes.isEmpty()) return;
    const QString path = QFileDialog::getSaveFileName(
        this, trText(QStringLiteral("导出广播结果")), QStringLiteral("cluster-broadcast.csv"),
        trText(QStringLiteral("CSV 文件 (*.csv)")));
    if (path.isEmpty()) return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    const QByteArray data = formatClusterBroadcastCsv(lastResult_).toUtf8();
    file.write(data);
    file.commit();
}

void ClusterSqlBroadcastPage::populateResults(const ClusterSqlBroadcastResult &result) {
    outcomeTable_->setRowCount(0);
    for (const auto &o : result.outcomes) {
        if (o.targetLabel.isEmpty() && o.endpoint.isEmpty()) continue;
        const int r = outcomeTable_->rowCount();
        outcomeTable_->insertRow(r);
        const QString status = o.succeeded ? trText(QStringLiteral("成功")) : trText(QStringLiteral("失败"));
        const QString info = o.succeeded
            ? (o.rows.isEmpty() ? trText(QStringLiteral("影响 %1 行")).arg(o.affectedRows) : trText(QStringLiteral("%1 列")).arg(o.columns.size()))
            : o.error;
        setRowCells(outcomeTable_, r, QStringList{
            o.targetLabel, o.endpoint, o.role, status,
            QString::number(o.durationMs), QString::number(int(o.rows.size())), info});
    }
    if (outcomeTable_->rowCount() > 0) {
        outcomeTable_->selectRow(0);
        showNodeDetail(0);
    }

    // Build merged table across all succeeded nodes.
    QStringList cols{QStringLiteral("_node"), QStringLiteral("_role")};
    QSet<QString> seen;
    for (const auto &o : result.outcomes) {
        for (const QString &c : o.columns) {
            if (!seen.contains(c)) {
                seen.insert(c);
                cols.append(c);
            }
        }
    }
    mergedTable_->clear();
    mergedTable_->setColumnCount(int(cols.size()));
    mergedTable_->setHorizontalHeaderLabels(cols);
    mergedTable_->setRowCount(0);
    for (const auto &o : result.outcomes) {
        if (!o.succeeded) continue;
        for (const auto &row : o.rows) {
            const int mr = mergedTable_->rowCount();
            mergedTable_->insertRow(mr);
            QHash<QString, QString> map;
            for (int c = 0; c < int(o.columns.size()) && c < int(row.size()); ++c)
                map.insert(o.columns.at(c), row.at(c).isNull() ? QString{} : row.at(c).toString());
            QStringList cells{o.targetLabel, o.role};
            for (int i = 2; i < int(cols.size()); ++i) cells.append(map.value(cols.at(i)));
            setRowCells(mergedTable_, mr, cells);
        }
    }
}

void ClusterSqlBroadcastPage::showNodeDetail(int row) {
    if (row < 0 || row >= int(lastResult_.outcomes.size())) return;
    const auto &o = lastResult_.outcomes.at(row);
    detailTable_->clear();
    if (!o.succeeded || o.columns.isEmpty()) {
        detailTable_->setColumnCount(1);
        detailTable_->setHorizontalHeaderLabels(QStringList{trText(QStringLiteral("详情"))});
        detailTable_->setRowCount(1);
        detailTable_->setItem(0, 0, roItem(o.succeeded ? trText(QStringLiteral("影响 %1 行")).arg(o.affectedRows) : o.error));
        return;
    }
    detailTable_->setColumnCount(int(o.columns.size()));
    detailTable_->setHorizontalHeaderLabels(o.columns);
    detailTable_->setRowCount(int(o.rows.size()));
    for (int r = 0; r < int(o.rows.size()); ++r) {
        const auto &rowData = o.rows.at(r);
        for (int c = 0; c < int(o.columns.size()) && c < int(rowData.size()); ++c)
            detailTable_->setItem(r, c, roItem(rowData.at(c).isNull() ? QString{} : rowData.at(c).toString()));
    }
}

void ClusterSqlBroadcastPage::refreshThemeStyles() {
    polishPanels({}, cards_);
}

} // namespace quesail::ui
