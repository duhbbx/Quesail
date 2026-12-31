// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "semantic_graph_inspector_dialog.hpp"

#include "quesail/database_storage_usage.hpp"
#include "quesail/i18n.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/semantic_graph.hpp"
#include "quesail/semantic_graph_queries.hpp"
#include "quesail/ui_theme.hpp"
#include "semantic_graph_workspace_indexer.hpp"

#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QSplitter>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {

namespace {

constexpr int kRoleProfile = Qt::UserRole;
constexpr int kRoleDatabase = Qt::UserRole + 1;
constexpr int kRoleSchema = Qt::UserRole + 2;
constexpr int kRoleKind = Qt::UserRole + 3;
constexpr int kRoleName = Qt::UserRole + 4;
constexpr int kRoleColumn = Qt::UserRole + 5;

quesail::ComplianceRiskLevel toRiskLevel(quesail::GovernanceSensitivity level) {
    if (level == quesail::GovernanceSensitivity::Critical)
        return quesail::ComplianceRiskLevel::Critical;
    if (level == quesail::GovernanceSensitivity::High)
        return quesail::ComplianceRiskLevel::High;
    if (level == quesail::GovernanceSensitivity::Medium)
        return quesail::ComplianceRiskLevel::Medium;
    return quesail::ComplianceRiskLevel::Low;
}

QString formatNodeDisplayName(const quesail::EntityId &id) {
    if (id.kind == quesail::EntityKind::Script)
        return id.name;
    QString out = id.schema.isEmpty() ? id.name : (id.schema + QLatin1Char('.') + id.name);
    if (!id.column.isEmpty())
        out += QLatin1Char('.') + id.column;
    return out;
}

} // namespace

SemanticGraphInspectorDialog::SemanticGraphInspectorDialog(const quesail::SemanticGraph *graph,
                                                           SemanticGraphWorkspaceIndexer *indexer,
                                                           QWidget *parent)
    : Dialog(parent),
      graph_(graph),
      indexer_(indexer) {
    setObjectName(QStringLiteral("semanticGraphInspectorDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("依赖图")));
    resize(860, 560);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    statsStrip_ = new QFrame(this);
    statsStrip_->setFrameShape(QFrame::StyledPanel);
    statsStrip_->setAutoFillBackground(true);
    auto *stripLayout = new QHBoxLayout(statsStrip_);
    stripLayout->setContentsMargins(10, 8, 10, 8);
    statsLabel_ = new QLabel(statsStrip_);
    statsLabel_->setObjectName(QStringLiteral("semanticGraphStatsLabel"));
    statsLabel_->setWordWrap(true);
    statsLabel_->setTextFormat(Qt::PlainText);
    stripLayout->addWidget(statsLabel_, 1);
    root->addWidget(statsStrip_);

    auto *bar = new QHBoxLayout();
    bar->setSpacing(8);
    searchInput_ = new TextInput(this);
    searchInput_->setObjectName(QStringLiteral("semanticGraphSearchInput"));
    searchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索")));
    bar->addWidget(searchInput_, 1);

    auto *searchBtn = new PushButton(quesail::trText(QStringLiteral("搜索")), this);
    searchBtn->setObjectName(QStringLiteral("semanticGraphSearchButton"));
    bar->addWidget(searchBtn);

    auto *refreshBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    refreshBtn->setObjectName(QStringLiteral("semanticGraphRefreshButton"));
    bar->addWidget(refreshBtn);
    root->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    nodesTree_ = new ObjectTree(splitter);
    nodesTree_->setObjectName(QStringLiteral("semanticGraphNodesTree"));
    nodesTree_->setColumnCount(3);
    nodesTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("对象名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("摘要")),
    });
    nodesTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    nodesTree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    nodesTree_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    splitter->addWidget(nodesTree_);

    detailsTree_ = new ObjectTree(splitter);
    detailsTree_->setObjectName(QStringLiteral("semanticGraphDetailsTree"));
    detailsTree_->setColumnCount(3);
    detailsTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("对象名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("影响说明")),
    });
    detailsTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    detailsTree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    detailsTree_->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    splitter->addWidget(detailsTree_);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    root->addWidget(splitter, 1);

    auto *footer = new QHBoxLayout();
    footer->addStretch(1);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    closeBtn->setObjectName(QStringLiteral("semanticGraphCloseButton"));
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(searchBtn, &QPushButton::clicked, this, [this] {
        searchNodes(searchInput_->text());
    });
    connect(searchInput_, &QLineEdit::returnPressed, this, [this] {
        searchNodes(searchInput_->text());
    });
    connect(refreshBtn, &QPushButton::clicked, this, [this] {
        if (indexer_) {
            indexer_->scanOpenTabs();
            indexer_->refreshQueryLibraryAsync();
        }
        refreshStats();
        searchNodes(searchInput_->text());
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
    connect(nodesTree_, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *cur, QTreeWidgetItem *) {
                if (!cur) {
                    detailsTree_->clear();
                    return;
                }
                quesail::EntityId id;
                id.profileId = cur->data(0, kRoleProfile).toString();
                id.database = cur->data(0, kRoleDatabase).toString();
                id.schema = cur->data(0, kRoleSchema).toString();
                id.kind = static_cast<quesail::EntityKind>(cur->data(0, kRoleKind).toInt());
                id.name = cur->data(0, kRoleName).toString();
                id.column = cur->data(0, kRoleColumn).toString();
                populateNodeDetails(id);
            });

    applyTheme();
    refreshStats();
    searchNodes({});
}

void SemanticGraphInspectorDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange)
        applyTheme();
}

void SemanticGraphInspectorDialog::applyTheme() {
    const auto &colors = quesail::activeThemeSpec().colors;
    if (statsStrip_) {
        QPalette pal = statsStrip_->palette();
        pal.setColor(QPalette::Window, QColor(colors.bgSubtle));
        pal.setColor(QPalette::WindowText, QColor(colors.textPrimary));
        statsStrip_->setPalette(pal);
    }
    if (statsLabel_) {
        QPalette pal = statsLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(colors.textPrimary));
        statsLabel_->setPalette(pal);
    }
}

QString SemanticGraphInspectorDialog::entityKindLabel(int kindValue) {
    const auto k = static_cast<quesail::EntityKind>(kindValue);
    if (k == quesail::EntityKind::Table)
        return quesail::trText(QStringLiteral("表"));
    if (k == quesail::EntityKind::View || k == quesail::EntityKind::MaterializedView)
        return quesail::trText(QStringLiteral("视图"));
    if (k == quesail::EntityKind::Column)
        return quesail::trText(QStringLiteral("列"));
    if (k == quesail::EntityKind::Routine || k == quesail::EntityKind::Trigger)
        return quesail::trText(QStringLiteral("存储过程"));
    if (k == quesail::EntityKind::Script)
        return quesail::trText(QStringLiteral("本地脚本"));
    return quesail::entityKindKey(k);
}

void SemanticGraphInspectorDialog::refreshStats() {
    if (!graph_) {
        statsLabel_->setText(quesail::trText(QStringLiteral("暂无数据")));
        return;
    }
    const quesail::SemanticGraphStats st = graph_->stats();
    const QString hitText = st.lookupCount > 0
                                ? (QString::number(qRound(double(st.lookupHits) * 100.0 / double(st.lookupCount))) +
                                   QLatin1Char('%'))
                                : QStringLiteral("-");
    const QStringList parts{
        quesail::trText(QStringLiteral("版本")) + QStringLiteral(": r") + QString::number(st.revision),
        quesail::trText(QStringLiteral("节点")) + QStringLiteral(": ") + QString::number(st.totalNodes),
        quesail::trText(QStringLiteral("表")) + QStringLiteral(": ") + QString::number(st.tableCount),
        quesail::trText(QStringLiteral("视图")) + QStringLiteral(": ") + QString::number(st.viewCount),
        quesail::trText(QStringLiteral("列")) + QStringLiteral(": ") + QString::number(st.columnCount),
        quesail::trText(QStringLiteral("存储过程")) + QStringLiteral(": ") + QString::number(st.routineCount),
        quesail::trText(QStringLiteral("本地脚本")) + QStringLiteral(": ") + QString::number(st.scriptCount),
        quesail::trText(QStringLiteral("总占用")) + QStringLiteral(": ") + QString::number(st.storageCoveredNodes),
        quesail::trText(QStringLiteral("隐私合规扫描")) + QStringLiteral(": ") + QString::number(st.governanceCoveredNodes),
        quesail::trText(QStringLiteral("命中率")) + QStringLiteral(": ") + hitText,
    };
    statsLabel_->setText(parts.join(QStringLiteral("  ·  ")));
}

void SemanticGraphInspectorDialog::searchNodes(const QString &query) {
    nodesTree_->clear();
    detailsTree_->clear();
    if (!graph_)
        return;
    QVector<quesail::SemanticNode> hits = graph_->searchByName({}, query.trimmed(), 120);
    std::sort(hits.begin(), hits.end(), [](const quesail::SemanticNode &a, const quesail::SemanticNode &b) {
        if (a.id.kind != b.id.kind)
            return int(a.id.kind) < int(b.id.kind);
        const int cmp = formatNodeDisplayName(a.id).compare(formatNodeDisplayName(b.id), Qt::CaseInsensitive);
        if (cmp != 0)
            return cmp < 0;
        return a.id.canonicalKey() < b.id.canonicalKey();
    });
    for (int i = 0; i < int(hits.size()); ++i) {
        const quesail::SemanticNode &n = hits.at(i);
        auto *item = new QTreeWidgetItem(nodesTree_);
        item->setText(0, formatNodeDisplayName(n.id));
        item->setText(1, entityKindLabel(int(n.id.kind)));
        QStringList badges;
        if (n.storage.present)
            badges.append(quesail::formatUsageBytes(n.storage.totalBytes));
        if (n.governance.present)
            badges.append(quesail::complianceRiskLevelLabel(toRiskLevel(n.governance.highestRisk)));
        item->setText(2, badges.join(QStringLiteral(" · ")));
        item->setData(0, kRoleProfile, n.id.profileId);
        item->setData(0, kRoleDatabase, n.id.database);
        item->setData(0, kRoleSchema, n.id.schema);
        item->setData(0, kRoleKind, int(n.id.kind));
        item->setData(0, kRoleName, n.id.name);
        item->setData(0, kRoleColumn, n.id.column);
    }
    if (nodesTree_->topLevelItemCount() > 0)
        nodesTree_->setCurrentItem(nodesTree_->topLevelItem(0));
}

void SemanticGraphInspectorDialog::populateNodeDetails(const quesail::EntityId &id) {
    detailsTree_->clear();
    if (!graph_ || !id.isValid())
        return;
    const quesail::EntitySemanticSummary summary = graph_->summarizeEntity(id);
    if (summary.node.has_value()) {
        if (summary.node->storage.present) {
            auto *row = new QTreeWidgetItem(detailsTree_);
            row->setText(0, quesail::trText(QStringLiteral("总占用")));
            row->setText(1, quesail::trText(QStringLiteral("统计")));
            QString detail = quesail::formatUsageBytes(summary.node->storage.totalBytes);
            if (summary.node->storage.estimatedRows >= 0) {
                detail += QStringLiteral(" · ") + quesail::trText(QStringLiteral("估算行数")) +
                          QStringLiteral(": ") + QString::number(summary.node->storage.estimatedRows);
            }
            row->setText(2, detail);
        }
        if (summary.node->governance.present) {
            auto *row = new QTreeWidgetItem(detailsTree_);
            row->setText(0, quesail::trText(QStringLiteral("隐私合规扫描")));
            row->setText(1, quesail::complianceRiskLevelLabel(toRiskLevel(summary.node->governance.highestRisk)));
            row->setText(2, summary.node->governance.findingKinds.join(QStringLiteral(", ")));
        }
    }

    if (id.kind == quesail::EntityKind::Column) {
        const QVector<quesail::EntityId> origins = graph_->traceViewColumnOrigins(id, 4);
        for (int i = 0; i < int(origins.size()); ++i) {
            auto *row = new QTreeWidgetItem(detailsTree_);
            row->setText(0, formatNodeDisplayName(origins.at(i)));
            row->setText(1, quesail::trText(QStringLiteral("来源")));
            row->setText(2, entityKindLabel(int(origins.at(i).kind)));
        }
    }

    const quesail::SemanticImpactReport impact = quesail::computeSemanticDropImpact(*graph_, id, 3, 64);
    for (int i = 0; i < int(impact.affected.size()); ++i) {
        const quesail::SemanticImpactEntry &entry = impact.affected.at(i);
        if (entry.entity.kind == quesail::EntityKind::Column)
            continue;
        auto *row = new QTreeWidgetItem(detailsTree_);
        row->setText(0, formatNodeDisplayName(entry.entity));
        row->setText(1, entityKindLabel(int(entry.entity.kind)));
        QString note = quesail::trText(QStringLiteral("依赖对象")) +
                       QStringLiteral(" (d=") + QString::number(entry.depth) + QLatin1Char(')');
        if (!entry.label.isEmpty())
            note += QStringLiteral(" · ") + entry.label;
        row->setText(2, note);
    }
    refreshStats();
}

int SemanticGraphInspectorDialog::matchedNodeCount() const {
    return nodesTree_ ? nodesTree_->topLevelItemCount() : 0;
}

int SemanticGraphInspectorDialog::detailRowCount() const {
    return detailsTree_ ? detailsTree_->topLevelItemCount() : 0;
}

QString SemanticGraphInspectorDialog::statsSummaryText() const {
    return statsLabel_ ? statsLabel_->text() : QString{};
}

} // namespace quesail::ui
