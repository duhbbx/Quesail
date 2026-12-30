// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cluster_probe_dialog.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QClipboard>
#include <QColor>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QTableWidget>
#include <QVBoxLayout>
#include <thread>

namespace quesail::ui {

QString clusterHostPlaceholderFor(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::MogDb:
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::Kingbase:
    case DatabaseKind::Vastbase:
    case DatabaseKind::HighGo:
        return trText(QStringLiteral("主机名或 IP，集群可用 h1:5432,h2:5432"));
    case DatabaseKind::Dameng:
        return trText(QStringLiteral("主机名或 IP，集群可用 h1:5236,h2:5236"));
    case DatabaseKind::Oracle:
        return trText(QStringLiteral("主机名或 IP，RAC/DG 可用 h1:1521,h2:1521"));
    case DatabaseKind::MySQL:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::GreatSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
        return trText(QStringLiteral("主机名或 IP，集群可用 h1:3306,h2:3306"));
    case DatabaseKind::MongoDb:
    case DatabaseKind::DocumentDb:
        return trText(QStringLiteral("主机名或 IP，副本集可用 h1:27017,h2:27017"));
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
        return trText(QStringLiteral("主机名或 IP，集群可用 h1:2881,h2:2881"));
    case DatabaseKind::TiDB:
        return trText(QStringLiteral("主机名或 IP，集群可用 h1:4000,h2:4000"));
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
        return trText(QStringLiteral("主机名或 IP，多 FE 可用 fe1:9030,fe2:9030"));
    case DatabaseKind::ClickHouse:
        return trText(QStringLiteral("主机名或 IP，集群可用 h1:8123,h2:8123"));
    default:
        return trText(QStringLiteral("主机名或 IP 地址"));
    }
}

void openClusterSeedProbeDialog(const ConnectionProfile &profile, QWidget *parent) {
    auto *dlg = new ClusterProbeDialog(profile, parent);
    dlg->show();
    dlg->startProbe();
}

ClusterProbeDialog::ClusterProbeDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("clusterProbeDialog"));
    setWindowTitle(trText(QStringLiteral("集群种子节点健康探测")));
    resize(780, 420);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    auto *topRow = new QHBoxLayout();
    summaryLabel_ = new QLabel(trText(QStringLiteral("准备探测全部种子节点")), this);
    summaryLabel_->setProperty("muted", true);
    reprobeBtn_ = new PushButton(trText(QStringLiteral("重新探测")), this);
    reprobeBtn_->setProperty("primary", true);
    connect(reprobeBtn_, &PushButton::clicked, this, [this] { startProbe(); });
    copyBtn_ = new PushButton(trText(QStringLiteral("复制报告")), this);
    connect(copyBtn_, &PushButton::clicked, this, [this] {
        if (auto *cb = QGuiApplication::clipboard())
            cb->setText(formatClusterProbeReport(lastSummary_));
    });
    topRow->addWidget(summaryLabel_, 1);
    topRow->addWidget(copyBtn_);
    topRow->addWidget(reprobeBtn_);
    root->addLayout(topRow);

    table_ = new QTableWidget(0, 6, this);
    table_->setObjectName(QStringLiteral("clusterProbeTable"));
    table_->setHorizontalHeaderLabels(QStringList{
        trText(QStringLiteral("地址")), trText(QStringLiteral("状态")),
        trText(QStringLiteral("角色")), trText(QStringLiteral("延迟(ms)")),
        trText(QStringLiteral("版本")), trText(QStringLiteral("错误详情"))});
    table_->verticalHeader()->setVisible(false);
    table_->setAlternatingRowColors(true);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(0, 150);
    table_->setColumnWidth(1, 70);
    table_->setColumnWidth(2, 130);
    table_->setColumnWidth(3, 80);
    table_->setColumnWidth(4, 110);
    root->addWidget(table_, 1);

    auto *closeRow = new QHBoxLayout();
    closeRow->addStretch(1);
    auto *closeBtn = new PushButton(trText(QStringLiteral("关闭")), this);
    connect(closeBtn, &PushButton::clicked, this, &QDialog::reject);
    closeRow->addWidget(closeBtn);
    root->addLayout(closeRow);

    applyTheme(this);
}

ClusterProbeDialog::~ClusterProbeDialog() {
    if (cancel_)
        cancel_->store(true);
}

void ClusterProbeDialog::startProbe() {
    if (busy_)
        return;
    busy_ = true;
    reprobeBtn_->setEnabled(false);
    summaryLabel_->setText(trText(QStringLiteral("正在并发探测集群种子节点")));
    cancel_ = cancellation();
    const Cancellation tok = cancel_;
    const ConnectionProfile prof = profile_;
    QPointer<ClusterProbeDialog> self(this);

    std::thread([self, prof, tok] {
        const auto summary = probeClusterSeeds(prof, tok, 4);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, summary] {
            if (self.isNull())
                return;
            self->busy_ = false;
            self->reprobeBtn_->setEnabled(true);
            self->lastSummary_ = summary;
            self->populateSummary(summary);
        }, Qt::QueuedConnection);
    }).detach();
}

void ClusterProbeDialog::populateSummary(const ClusterSeedProbeSummary &summary) {
    table_->setRowCount(0);
    const auto &colors = activeThemeSpec().colors;
    for (const auto &n : summary.nodes) {
        if (n.endpoint.isEmpty())
            continue;
        const int r = table_->rowCount();
        table_->insertRow(r);
        const QString status = n.online ? trText(QStringLiteral("在线")) : trText(QStringLiteral("离线"));
        const QStringList vals{n.endpoint, status, n.role, QString::number(n.latencyMs), n.version, n.error};
        for (int c = 0; c < int(vals.size()); ++c) {
            auto *item = new QTableWidgetItem(vals.at(c));
            item->setFlags(item->flags() & ~Qt::ItemIsEditable);
            if (c == 1)
                item->setForeground(QColor(n.online ? colors.success : colors.danger));
            table_->setItem(r, c, item);
        }
    }
    summaryLabel_->setText(
        trText(QStringLiteral("在线 %1 / 离线 %2 · 总耗时 %3 ms"))
            .arg(summary.onlineCount).arg(summary.offlineCount).arg(summary.totalDurationMs));
}

} // namespace quesail::ui
