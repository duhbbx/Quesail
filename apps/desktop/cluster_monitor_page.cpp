// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cluster_monitor_page.hpp"

#include "components.hpp"
#include "dba_cluster_attach.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemView>
#include <QClipboard>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMetaObject>
#include <QPointer>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <thread>

namespace quesail::ui {
namespace {

QTableWidgetItem *roCell(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

void fillTable(QTableWidget *table, const QStringList &cols, const QVector<QStringList> &rows) {
    table->clear();
    table->setColumnCount(int(cols.size()));
    table->setHorizontalHeaderLabels(cols);
    table->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &row = rows.at(r);
        for (int c = 0; c < int(cols.size()) && c < int(row.size()); ++c)
            table->setItem(r, c, roCell(row.at(c)));
    }
    autoFitTableColumns(table);
}

} // namespace

GenericClusterMonitorPage::GenericClusterMonitorPage(
    const ConnectionProfile &profile,
    ClusterMonitorFamily family,
    std::function<void(const QString &)> logCallback,
    std::function<void(const QString &, const QString &)> onRoleUpdated,
    std::function<void(const QVector<ClusterMemberEndpoint> &)> onEndpointsDiscovered,
    QWidget *parent)
    : QWidget(parent),
      profile_(profile),
      family_(family),
      log_(std::move(logCallback)),
      onRoleUpdated_(std::move(onRoleUpdated)),
      onEndpointsDiscovered_(std::move(onEndpointsDiscovered)),
      autoTimer_(new QTimer(this)) {
    setObjectName(QStringLiteral("clusterMonitorPage"));
    buildUi();
    connect(autoTimer_, &QTimer::timeout, this, [this] { refreshAll(); });
}

GenericClusterMonitorPage::~GenericClusterMonitorPage() {
    if (autoTimer_)
        autoTimer_->stop();
    if (cancel_)
        cancel_->store(true);
}

GenericClusterMonitorPage::KpiRefs GenericClusterMonitorPage::makeKpiCard(const QString &titleText, QWidget *parent) {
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

QTableWidget *GenericClusterMonitorPage::makeTable(const QStringList &headers, QWidget *parent) {
    auto *t = new QTableWidget(0, int(headers.size()), parent);
    t->setHorizontalHeaderLabels(headers);
    t->verticalHeader()->setVisible(false);
    t->setAlternatingRowColors(true);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->horizontalHeader()->setStretchLastSection(true);
    autoFitTableColumns(t);
    return t;
}

void GenericClusterMonitorPage::buildUi() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 4, 0);
    outer->setSpacing(10);

    auto *barCard = new QFrame(this);
    styleCardPanel(barCard);
    cards_.push_back(barCard);
    auto *bar = new QHBoxLayout(barCard);
    bar->setContentsMargins(12, 8, 12, 8);
    bar->setSpacing(8);

    refreshBtn_ = new PushButton(trText(QStringLiteral("刷新监控")), barCard);
    refreshBtn_->setObjectName(QStringLiteral("genericClusterRefreshBtn"));
    refreshBtn_->setProperty("primary", true);
    connect(refreshBtn_, &PushButton::clicked, this, [this] { refreshAll(); });
    bar->addWidget(refreshBtn_);

    auto *previewBtn = new PushButton(trText(QStringLiteral("预览监控 SQL")), barCard);
    connect(previewBtn, &PushButton::clicked, this, [this] {
        if (log_)
            log_(buildClusterMonitorPreviewSql(family_, profile_.driver));
    });
    bar->addWidget(previewBtn);

    sshOsBtn_ = new PushButton(trText(QStringLiteral("SSH 宿主机资源")), barCard);
    sshOsBtn_->setObjectName(QStringLiteral("clusterSshOsBtn"));
    connect(sshOsBtn_, &PushButton::clicked, this, [this] { onFetchSshTelemetry(); });
    bar->addWidget(sshOsBtn_);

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

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(trText(QStringLiteral("就绪")), barCard);
    statusLabel_->setProperty("muted", true);
    bar->addStretch(1);
    bar->addWidget(statusLabel_);
    outer->addWidget(barCard);

    auto *kpiRow = new QHBoxLayout();
    kpiRow->setSpacing(8);
    const QStringList defaultTitles{
        trText(QStringLiteral("节点角色")),
        trText(QStringLiteral("集群模式")),
        trText(QStringLiteral("拓扑成员")),
        trText(QStringLiteral("已发现节点")),
    };
    for (const QString &title : defaultTitles) {
        KpiRefs ref = makeKpiCard(title, this);
        kpiRow->addWidget(ref.card, 1);
        kpis_.push_back(ref);
    }
    outer->addLayout(kpiRow);

    auto *topoCard = new QFrame(this);
    styleCardPanel(topoCard);
    cards_.push_back(topoCard);
    auto *topoLay = new QVBoxLayout(topoCard);
    topoLay->setContentsMargins(12, 10, 12, 10);
    topoLay->setSpacing(6);
    auto *topoTitle = new QLabel(trText(QStringLiteral("集群拓扑与节点状态")), topoCard);
    applyRelativeFont(topoTitle, 1, true);
    topoLay->addWidget(topoTitle);
    topologyTable_ = makeTable(QStringList{trText(QStringLiteral("节点")), trText(QStringLiteral("状态"))}, topoCard);
    topologyTable_->setMaximumHeight(185);
    topologyTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(topologyTable_, &QWidget::customContextMenuRequested,
            this, [this](const QPoint &pos) { onTopologyContextMenu(pos); });
    topoLay->addWidget(topologyTable_);
    outer->addWidget(topoCard);

    auto *detailCard = new QFrame(this);
    styleCardPanel(detailCard);
    cards_.push_back(detailCard);
    auto *detailLay = new QVBoxLayout(detailCard);
    detailLay->setContentsMargins(12, 10, 12, 10);
    detailTabs_ = new QTabWidget(detailCard);
    detailLay->addWidget(detailTabs_);
    outer->addWidget(detailCard, 1);
}

void GenericClusterMonitorPage::onAutoIntervalChanged(int index) {
    if (!intervalSelect_ || !autoTimer_)
        return;
    const int ms = intervalSelect_->itemData(index).toInt();
    if (ms <= 0) {
        autoTimer_->stop();
    } else {
        consecutiveErrors_ = 0;
        autoTimer_->start(ms);
    }
}

void GenericClusterMonitorPage::refreshAll() {
    if (busy_)
        return;
    busy_ = true;
    refreshBtn_->setEnabled(false);
    statusLabel_->setText(trText(QStringLiteral("正在采集集群指标")));
    cancel_ = cancellation();
    const Cancellation tok = cancel_;
    const ConnectionProfile prof = profile_;
    const ClusterMonitorFamily fam = family_;
    QPointer<GenericClusterMonitorPage> self(this);

    std::thread([self, prof, fam, tok] {
        const auto snap = fetchClusterMonitorSnapshot(prof, fam, tok);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, snap] {
            if (self.isNull())
                return;
            self->busy_ = false;
            self->refreshBtn_->setEnabled(true);
            if (snap.cancelled) {
                quesail::ui::setStatusLabelText(self->statusLabel_, trText(QStringLiteral("已停止")), quesail::ui::StatusTone::Warning);
                return;
            }
            if (!snap.fatalError.isEmpty()) {
                ++self->consecutiveErrors_;
                quesail::ui::setStatusLabelText(self->statusLabel_, snap.fatalError, quesail::ui::StatusTone::Error);
                if (shouldPauseMonitorAutoRefresh(true, snap.fatalError, self->consecutiveErrors_)) {
                    self->autoTimer_->stop();
                    self->intervalSelect_->setCurrentIndex(0);
                    quesail::ui::setStatusLabelText(self->statusLabel_,
                        trText(QStringLiteral("监控已自动暂停：%1")).arg(snap.fatalError), quesail::ui::StatusTone::Error);
                }
                return;
            }
            self->consecutiveErrors_ = 0;
            self->applySnapshot(snap);
        }, Qt::QueuedConnection);
    }).detach();
}

void GenericClusterMonitorPage::applySnapshot(const ClusterMonitorSnapshot &snap) {
    for (int i = 0; i < int(kpis_.size()) && i < int(snap.kpis.size()); ++i) {
        kpis_[i].title->setText(snap.kpis.at(i).title);
        kpis_[i].value->setText(snap.kpis.at(i).value.isEmpty() ? QStringLiteral("—") : snap.kpis.at(i).value);
        kpis_[i].sub->setText(snap.kpis.at(i).subtext);
    }
    fillTable(topologyTable_, snap.topologyColumns, snap.topologyRows);

    while (detailTabs_->count() > 0) {
        QWidget *w = detailTabs_->widget(0);
        detailTabs_->removeTab(0);
        if (w != sshOsTable_)
            delete w;
    }
    for (const auto &tab : snap.detailTabs) {
        auto *tbl = makeTable(tab.columns, detailTabs_);
        fillTable(tbl, tab.columns, tab.rows);
        detailTabs_->addTab(tbl, tab.title);
    }
    if (sshOsTable_)
        detailTabs_->addTab(sshOsTable_, trText(QStringLiteral("宿主机 OS (SSH)")));

    lastEndpoints_ = snap.discoveredEndpoints;
    statusLabel_->setText(snap.warnings.isEmpty()
        ? trText(QStringLiteral("监控已刷新"))
        : trText(QStringLiteral("已刷新（%1 项视图受限）")).arg(int(snap.warnings.size())));
    if (onRoleUpdated_)
        onRoleUpdated_(snap.nodeRole, snap.roleBadgeKind);
    if (onEndpointsDiscovered_ && !snap.discoveredEndpoints.isEmpty())
        onEndpointsDiscovered_(snap.discoveredEndpoints);
}

void GenericClusterMonitorPage::setBroadcastCallbacks(
    std::function<void(const ClusterMemberEndpoint &, bool jumpToTab)> onSendToBroadcast) {
    onSendToBroadcast_ = std::move(onSendToBroadcast);
}

void GenericClusterMonitorPage::onFetchSshTelemetry() {
    if (sshBusy_)
        return;
    if (!profile_.ssh.enabled) {
        statusLabel_->setText(trText(QStringLiteral("请先在连接属性中配置 SSH 隧道凭据")));
        return;
    }
    QStringList hosts;
    for (const auto &ep : lastEndpoints_) {
        if (!ep.host.isEmpty())
            hosts.append(ep.host);
    }
    if (hosts.isEmpty()) {
        for (const auto &ep : parseClusterEndpoints(profile_.host, defaultClusterPortFor(profile_.driver)))
            hosts.append(ep.host);
    }
    if (hosts.isEmpty() && !profile_.ssh.host.trimmed().isEmpty())
        hosts.append(profile_.ssh.host.trimmed());

    sshBusy_ = true;
    sshOsBtn_->setEnabled(false);
    statusLabel_->setText(trText(QStringLiteral("正在通过 SSH 采集宿主机资源")));
    const ConnectionProfile prof = profile_;
    const Cancellation tok = cancellation();
    QPointer<GenericClusterMonitorPage> self(this);

    std::thread([self, prof, hosts, tok] {
        const auto rows = fetchClusterHostsSshTelemetry(prof, hosts, tok, 4);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, rows] {
            if (self.isNull())
                return;
            self->sshBusy_ = false;
            self->sshOsBtn_->setEnabled(true);
            self->populateSshTelemetryTab(rows);
            self->statusLabel_->setText(trText(QStringLiteral("SSH 宿主机资源采集完成")));
        }, Qt::QueuedConnection);
    }).detach();
}

void GenericClusterMonitorPage::populateSshTelemetryTab(const QVector<ClusterHostOsTelemetry> &rows) {
    const QStringList cols{
        trText(QStringLiteral("主机")), trText(QStringLiteral("状态")),
        trText(QStringLiteral("CPU%")), trText(QStringLiteral("内存")),
        trText(QStringLiteral("磁盘")), trText(QStringLiteral("负载 (1m/5m)")),
        trText(QStringLiteral("错误详情"))};
    QVector<QStringList> data;
    for (const auto &r : rows) {
        data.push_back(QStringList{
            r.host,
            r.succeeded ? trText(QStringLiteral("成功")) : trText(QStringLiteral("失败")),
            r.cpuPercent >= 0.0 ? QString::number(r.cpuPercent, 'f', 1) + QLatin1Char('%') : QStringLiteral("—"),
            r.memSummary.isEmpty() ? QStringLiteral("—") : r.memSummary,
            r.diskSummary.isEmpty() ? QStringLiteral("—") : r.diskSummary,
            r.loadSummary.isEmpty() ? QStringLiteral("—") : r.loadSummary,
            r.error});
    }
    if (!sshOsTable_) {
        sshOsTable_ = makeTable(cols, detailTabs_);
        detailTabs_->addTab(sshOsTable_, trText(QStringLiteral("宿主机 OS (SSH)")));
    } else if (detailTabs_->indexOf(sshOsTable_) < 0) {
        detailTabs_->addTab(sshOsTable_, trText(QStringLiteral("宿主机 OS (SSH)")));
    }
    fillTable(sshOsTable_, cols, data);
    detailTabs_->setCurrentWidget(sshOsTable_);
}

void GenericClusterMonitorPage::onTopologyContextMenu(const QPoint &pos) {
    const int row = topologyTable_->rowAt(pos.y());
    if (row < 0)
        return;
    ClusterMemberEndpoint chosen;
    if (row < int(lastEndpoints_.size())) {
        chosen = lastEndpoints_.at(row);
    } else {
        const QString first = topologyTable_->item(row, 0) ? topologyTable_->item(row, 0)->text().trimmed() : QString{};
        const QString second = topologyTable_->item(row, 1) ? topologyTable_->item(row, 1)->text().trimmed() : QString{};
        const QString raw = first.contains(QLatin1Char('.')) || first.contains(QLatin1Char(':')) ? first : second;
        const auto parsed = parseClusterEndpoints(raw, defaultClusterPortFor(profile_.driver));
        if (!parsed.isEmpty()) {
            chosen.nodeName = first;
            chosen.host = parsed.first().host;
            chosen.port = parsed.first().port;
        }
    }
    const QString endpointText = chosen.host.isEmpty()
        ? (topologyTable_->item(row, 0) ? topologyTable_->item(row, 0)->text() : QString{})
        : (chosen.host + QLatin1Char(':') + QString::number(chosen.port > 0 ? chosen.port : defaultClusterPortFor(profile_.driver)));

    QMenu menu(this);
    menu.addAction(trText(QStringLiteral("复制节点地址")), this, [endpointText] {
        if (auto *cb = QGuiApplication::clipboard())
            cb->setText(endpointText);
    });
    if (!chosen.host.isEmpty() && onSendToBroadcast_) {
        menu.addAction(trText(QStringLiteral("加入集群 SQL 广播")), this, [this, chosen] {
            onSendToBroadcast_(chosen, false);
        });
        menu.addAction(trText(QStringLiteral("定位到集群 SQL 广播")), this, [this, chosen] {
            onSendToBroadcast_(chosen, true);
        });
    }
    menu.addSeparator();
    menu.addAction(trText(QStringLiteral("预览节点运维 SQL")), this, [this, endpointText] {
        if (log_)
            log_(buildClusterNodeOpsPreviewSql(family_, profile_.driver, endpointText));
    });
    menu.exec(topologyTable_->viewport()->mapToGlobal(pos));
}

void GenericClusterMonitorPage::refreshThemeStyles() {
    for (QFrame *card : cards_) {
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

} // namespace quesail::ui
