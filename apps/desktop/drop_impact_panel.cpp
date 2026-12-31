// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "drop_impact_panel.hpp"
#include "chrome_buttons.hpp"
#include "connection_form.hpp"
#include "object_list_filter.hpp"
#include "search_highlights.hpp"
#include "semantic_graph_workspace_indexer.hpp"
#include "quesail/database.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/i18n.hpp"
#include "quesail/object_management.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/semantic_graph_queries.hpp"
#include "quesail/ui_theme.hpp"
#include <QSet>
#include <QBrush>
#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QProgressBar>
#include <QRunnable>
#include <QThreadPool>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {
namespace {
QThreadPool &dropImpactPool() {
    static QThreadPool pool;
    pool.setMaxThreadCount(2);
    return pool;
}

QLabel *makePill(const QString &text, const QString &bg, const QString &fg,
                 const QString &border, QWidget *parent) {
    auto *pill = new QLabel(text, parent);
    pill->setTextFormat(Qt::PlainText);
    pill->setProperty("dropImpactPill", true);
    pill->setStyleSheet(QStringLiteral(
        "QLabel[dropImpactPill=\"true\"] { background: %1; color: %2; "
        "border: 1px solid %3; border-radius: 2px; padding: 1px 8px; "
        "font-size: 11px; font-weight: 600; }")
        .arg(bg, fg, border));
    return pill;
}
} // namespace

DropImpactPanel::DropImpactPanel(const ConnectionProfile &profile,
                                 const QVector<CatalogNode> &targets,
                                 bool cascade,
                                 bool canConnect,
                                 QWidget *parent)
    : QFrame(parent),
      profile_(profile),
      targets_(targets),
      cascade_(cascade),
      canConnect_(canConnect) {
    setObjectName(QStringLiteral("databaseActionPanel"));
    setProperty("dropImpactPanel", true);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(13, 10, 13, 10);
    outer->setSpacing(8);

    auto *headerRow = new QHBoxLayout;
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(8);
    const QString titleText = quesail::trText(cascade_ ? QStringLiteral("级联删除影响预览") : QStringLiteral("依赖对象检查"));
    auto *heading = connectionForm::iconHeading(QStringLiteral("layers"), titleText, "databaseActionSection");
    titleLabel_ = heading->findChild<QLabel *>(QStringLiteral("databaseActionSection"));
    headerRow->addWidget(heading);

    pillsContainer_ = new QWidget(this);
    pillsLayout_ = new QHBoxLayout(pillsContainer_);
    pillsLayout_->setContentsMargins(0, 0, 0, 0);
    pillsLayout_->setSpacing(5);
    headerRow->addWidget(pillsContainer_);
    headerRow->addStretch(1);

    filterBox_ = new ObjectFilterBox(this, QStringLiteral("dropImpactFilter"));
    filterBox_->setPlaceholderText(quesail::trText(QStringLiteral("筛选对象")));
    filterBox_->setMaximumWidth(190);
    filterBox_->hide();
    filter_ = filterBox_->input();
    headerRow->addWidget(filterBox_);

    refresh_ = new Button(QStringLiteral("重新检测"), QStringLiteral("dropImpactRefresh"), QuickActionIcon::Refresh);
    refresh_->setParent(this);
    headerRow->addWidget(refresh_);
    outer->addLayout(headerRow);

    progress_ = new QProgressBar(this);
    progress_->setObjectName(QStringLiteral("dropImpactProgress"));
    progress_->setRange(0, 0);
    progress_->setTextVisible(false);
    progress_->setFixedHeight(4);
    progress_->hide();
    outer->addWidget(progress_);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("databaseActionHint"));
    statusLabel_->setTextFormat(Qt::PlainText);
    statusLabel_->setWordWrap(true);
    statusLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    outer->addWidget(statusLabel_);

    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("dropImpactTree"));
    tree_->setColumnCount(4);
    tree_->setHeaderLabels({
        quesail::trText(QStringLiteral("对象")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("影响方式")),
        quesail::trText(QStringLiteral("依赖路径"))
    });
    tree_->setRootIsDecorated(false);
    tree_->setUniformRowHeights(true);
    tree_->setAlternatingRowColors(true);
    tree_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->setMinimumHeight(130);
    tree_->setMaximumHeight(210);
    tree_->header()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    tree_->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    tree_->hide();
    outer->addWidget(tree_);

    bindViewSearchHighlight(tree_, filter_, false);
    connect(filterBox_, &ObjectFilterBox::filterChanged, this, [this] { applyFilter(); });
    connect(refresh_, &QToolButton::clicked, this, [this] {
        canConnect_ = true;
        startAnalysis();
    });

    applyTheme();
    if (!canConnect_) {
        refresh_->setEnabled(false);
        statusLabel_->setText(quesail::trText(QStringLiteral("当前连接尚未认证，暂无法预检依赖对象")));
    }
}

DropImpactPanel::~DropImpactPanel() {
    cancel();
}

void DropImpactPanel::changeEvent(QEvent *event) {
    QFrame::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyTheme();
        rebuildSummaryPills();
        rebuildTree();
    }
}

void DropImpactPanel::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    tree_->setStyleSheet(QStringLiteral(
        "QTreeWidget#dropImpactTree { background: %1; color: %2; border: 1px solid %3; "
        "border-radius: 3px; alternate-background-color: %4; }"
        "QTreeWidget#dropImpactTree::item { padding: 3px 6px; min-height: 22px; }"
        "QTreeWidget#dropImpactTree::item:selected { background: %5; color: %6; }"
        "QTreeWidget#dropImpactTree QHeaderView::section { background: %7; color: %8; "
        "border: 0; border-bottom: 1px solid %3; padding: 4px 8px; font-weight: 600; }")
        .arg(c.bgSurface, c.textPrimary, c.borderSubtle, c.bgSubtle,
             c.bgSelected, c.textSelected, c.bgSubtle, c.textSecondary));
    progress_->setStyleSheet(QStringLiteral(
        "QProgressBar#dropImpactProgress { background: %1; border: 0; border-radius: 2px; }"
        "QProgressBar#dropImpactProgress::chunk { background: %2; border-radius: 2px; }")
        .arg(c.bgSubtle, c.accent));
}

void DropImpactPanel::cancel() {
    if (cancel_) cancel_->store(true);
    running_ = false;
    if (progress_) progress_->hide();
    if (refresh_) refresh_->setEnabled(canConnect_);
}

void DropImpactPanel::setTargets(const QVector<CatalogNode> &targets) {
    cancel();
    targets_ = targets;
    items_.clear();
    if (tree_) {
        tree_->clear();
        tree_->hide();
    }
    if (filter_) {
        filter_->clear();
        filter_->hide();
    }
    if (canConnect_)
        startAnalysis();
}

void DropImpactPanel::setSemanticGraph(quesail::SemanticGraph *graph) {
    semanticGraph_ = graph;
}

const quesail::SemanticGraph *DropImpactPanel::resolveGraph() const {
    return semanticGraph_ ? semanticGraph_ : workspaceSemanticGraphForWindow(this);
}

quesail::SemanticGraph *DropImpactPanel::resolveMutableGraph() const {
    return semanticGraph_ ? semanticGraph_ : workspaceSemanticGraphMutableForWindow(this);
}

void DropImpactPanel::ingestRemoteResultIntoGraph(const DropImpactResult &result) {
    if (result.cancelled || !result.error.isEmpty() || result.items.isEmpty() || targets_.isEmpty())
        return;
    quesail::SemanticGraph *graph = resolveMutableGraph();
    if (!graph || profile_.id.trimmed().isEmpty())
        return;
    const CatalogNode &primary = targets_.first();
    CatalogDependencyObject refObj;
    refObj.kind = primary.kind;
    refObj.database = primary.database.isEmpty() ? profile_.database : primary.database;
    refObj.schema = primary.schema;
    refObj.object = primary.object.isEmpty() ? primary.name : primary.object;
    if (refObj.object.trimmed().isEmpty())
        return;

    CatalogDependencyResult deps;
    for (int i = 0; i < int(result.items.size()); ++i) {
        const DropImpactItem &it = result.items.at(i);
        if (it.depth != 1 || it.role == DropImpactRole::ContainedInSchema)
            continue;
        if (it.object.object.trimmed().isEmpty())
            continue;
        CatalogDependencyEdge e;
        e.dependent = it.object;
        e.referenced = refObj;
        if (!it.viaLabel.isEmpty())
            e.dependent.detail = it.viaLabel;
        deps.edges.append(std::move(e));
    }
    if (deps.edges.isEmpty())
        return;
    const QString scopeKey = QStringLiteral("drop-impact:") + profile_.id + QLatin1Char(':') +
                             refObj.database.toLower() + QLatin1Char(':') +
                             refObj.schema.toLower() + QLatin1Char(':') +
                             refObj.object.toLower();
    graph->ingestCatalogDependencies(profile_.id, profile_.driver, deps, scopeKey);
}

void DropImpactPanel::mergeSemanticGraphImpact() {
    targetStorage_ = {};
    targetGovernance_ = {};
    const quesail::SemanticGraph *graph = resolveGraph();
    if (!graph || profile_.id.trimmed().isEmpty() || targets_.isEmpty())
        return;

    auto dedupKey = [](const QString &kind, const QString &schema, const QString &obj) {
        return kind.trimmed().toLower() + QChar(0x1f) +
               schema.trimmed().toLower() + QChar(0x1f) +
               obj.trimmed().toLower();
    };
    QSet<QString> seen;
    for (int i = 0; i < int(items_.size()); ++i) {
        const auto &o = items_.at(i).object;
        seen.insert(dedupKey(o.kind, o.schema, o.object));
    }

    for (int t = 0; t < int(targets_.size()); ++t) {
        const CatalogNode &node = targets_.at(t);
        EntityId id;
        id.profileId = profile_.id.trimmed();
        id.database = node.database.trimmed().isEmpty() ? profile_.database.trimmed() : node.database.trimmed();
        id.schema = node.schema.trimmed();
        id.kind = entityKindFromMetadataString(node.kind);
        id.name = node.object.trimmed().isEmpty() ? node.name.trimmed() : node.object.trimmed();
        if (!id.isValid())
            continue;

        SemanticImpactReport report = computeSemanticDropImpact(*graph, id, 3, 64);
        if (report.affected.isEmpty() && !report.targetStorage.present &&
            !report.targetGovernance.present && !id.database.isEmpty()) {
            EntityId noDb = id;
            noDb.database.clear();
            report = computeSemanticDropImpact(*graph, noDb, 3, 64);
        }

        if (report.targetStorage.present &&
            (!targetStorage_.present || report.targetStorage.totalBytes > targetStorage_.totalBytes)) {
            targetStorage_ = report.targetStorage;
        }
        if (report.targetGovernance.present) {
            targetGovernance_.present = true;
            if (int(report.targetGovernance.highestRisk) > int(targetGovernance_.highestRisk))
                targetGovernance_.highestRisk = report.targetGovernance.highestRisk;
            for (int k = 0; k < int(report.targetGovernance.findingKinds.size()); ++k) {
                const QString &fk = report.targetGovernance.findingKinds.at(k);
                if (!targetGovernance_.findingKinds.contains(fk))
                    targetGovernance_.findingKinds.append(fk);
            }
        }

        for (int i = 0; i < int(report.affected.size()); ++i) {
            const SemanticImpactEntry &entry = report.affected.at(i);
            if (entry.entity.kind == EntityKind::Column)
                continue;
            DropImpactItem item;
            item.object.kind = entityKindKey(entry.entity.kind);
            item.object.database = entry.entity.database;
            item.object.schema = entry.entity.schema;
            item.object.object = entry.entity.name;
            item.depth = entry.depth;
            item.viaLabel = entry.label;
            item.crossSchema = (!id.schema.isEmpty() && !entry.entity.schema.isEmpty() &&
                                id.schema.compare(entry.entity.schema, Qt::CaseInsensitive) != 0);
            if (entry.entity.kind == EntityKind::Script || entry.relationKind == SemanticEdgeKind::ScriptReference) {
                item.object.kind = QStringLiteral("script");
                item.role = DropImpactRole::ReferenceBroken;
            } else if (entry.relationKind == SemanticEdgeKind::ForeignKey) {
                item.role = DropImpactRole::ConstraintRemoved;
            } else if (entry.entity.kind == EntityKind::View ||
                       entry.entity.kind == EntityKind::MaterializedView) {
                item.role = DropImpactRole::CascadeDropped;
            } else {
                item.role = DropImpactRole::ReferenceBroken;
            }
            const QString key = dedupKey(item.object.kind, item.object.schema, item.object.object);
            if (seen.contains(key))
                continue;
            seen.insert(key);
            items_.append(std::move(item));
        }
    }
}

void DropImpactPanel::startAnalysis() {
    if (!canConnect_) {
        DropImpactResult offline;
        offline.supported = false;
        offline.warning = quesail::trText(QStringLiteral("当前连接尚未认证，暂无法预检依赖对象"));
        applyResult(offline);
        return;
    }
    if (targets_.isEmpty() || !supportsDependencyGraph(profile_.driver)) {
        DropImpactResult unsupported;
        unsupported.supported = false;
        applyResult(unsupported);
        return;
    }
    cancel();
    cancel_ = quesail::cancellation();
    running_ = true;
    progress_->show();
    refresh_->setEnabled(false);
    tree_->hide();
    filter_->hide();
    statusLabel_->setText(quesail::trText(QStringLiteral("正在分析依赖对象…")));
    statusLabel_->show();

    ConnectionProfile target = profile_;
    target.advanced.initialSql.clear();
    target.advanced.connectTimeout = qBound(1, target.advanced.connectTimeout, 8);
    target.advanced.readTimeout = qBound(3, target.advanced.readTimeout ? target.advanced.readTimeout : 10, 15);
    const QVector<CatalogNode> targets = targets_;
    const bool cascade = cascade_;
    const Cancellation token = cancel_;

    QPointer<DropImpactPanel> guard(this);
    dropImpactPool().start(QRunnable::create(
        [guard, app = QCoreApplication::instance(), target = std::move(target),
         targets, cascade, token]() mutable {
            DropImpactResult res;
            try {
                auto db = quesail::connectDatabase(target);
                if (!token->load())
                    res = quesail::analyzeDropImpact(*db, target, targets, cascade, token);
                else
                    res.cancelled = true;
            } catch (const std::exception &e) {
                if (token->load()) res.cancelled = true;
                else res.error = QString::fromUtf8(e.what());
            } catch (...) {
                if (token->load()) res.cancelled = true;
                else res.error = QStringLiteral("依赖分析失败");
            }
            if (!app || token->load()) return;
            QMetaObject::invokeMethod(app, [guard, token, res = std::move(res)]() mutable {
                if (!guard || token->load()) return;
                guard->ingestRemoteResultIntoGraph(res);
                guard->applyResult(res);
            }, Qt::QueuedConnection);
        }));
}

void DropImpactPanel::setCascade(bool cascade) {
    if (cascade_ == cascade)
        return;
    cascade_ = cascade;
    if (titleLabel_) {
        titleLabel_->setText(quesail::trText(
            cascade_ ? QStringLiteral("级联删除影响预览") : QStringLiteral("依赖对象检查")));
    }
    rebuildSummaryPills();
    if (!items_.isEmpty()) {
        rebuildTree();
        applyFilter();
    }
}

int DropImpactPanel::blockingDependencyCount() const {
    int count = 0;
    for (const auto &it : items_) {
        if (it.role == DropImpactRole::CascadeDropped || it.role == DropImpactRole::ConstraintRemoved)
            ++count;
    }
    return count;
}

void DropImpactPanel::applyResult(const DropImpactResult &result) {
    running_ = false;
    lastResult_ = result;
    items_ = result.items;
    mergeSemanticGraphImpact();
    progress_->hide();
    refresh_->setEnabled(canConnect_);

    rebuildSummaryPills();
    rebuildTree();

    if (result.cancelled) {
        statusLabel_->setText(quesail::trText(QStringLiteral("依赖检测已取消")));
        statusLabel_->show();
        tree_->hide();
        filter_->hide();
        return;
    }
    if (!result.supported && items_.isEmpty()) {
        statusLabel_->setText(result.warning.isEmpty()
                                  ? quesail::trText(QStringLiteral("当前对象类型暂不支持依赖预检，删除规则以数据库返回为准"))
                                  : result.warning);
        statusLabel_->show();
        tree_->hide();
        filter_->hide();
        emit analysisFinished(int(items_.size()), blockingDependencyCount());
        return;
    }
    if (!result.error.isEmpty()) {
        statusLabel_->setText(quesail::trText(QStringLiteral("依赖检测失败：%1")).arg(result.error));
        statusLabel_->show();
        tree_->setVisible(!items_.isEmpty());
        filter_->setVisible(items_.size() >= 6);
        emit analysisFinished(int(items_.size()), blockingDependencyCount());
        return;
    }

    if (items_.isEmpty()) {
        QString msg = quesail::trText(QStringLiteral("未发现其他对象依赖当前目标"));
        if (!result.warning.isEmpty())
            msg += QStringLiteral(" · ") + result.warning;
        statusLabel_->setText(msg);
        statusLabel_->show();
        tree_->hide();
        filter_->hide();
        emit analysisFinished(0, 0);
        return;
    }

    QString note;
    if (result.truncated)
        note = quesail::trText(QStringLiteral("影响对象超过上限，仅显示前 %1 项")).arg(items_.size());
    if (!result.warning.isEmpty())
        note = note.isEmpty() ? result.warning : (note + QStringLiteral(" · ") + result.warning);
    statusLabel_->setText(note);
    statusLabel_->setVisible(!note.isEmpty());
    tree_->show();
    filter_->setVisible(items_.size() >= 6);
    applyFilter();
    emit analysisFinished(int(items_.size()), blockingDependencyCount());
}

void DropImpactPanel::rebuildSummaryPills() {
    while (auto *item = pillsLayout_->takeAt(0)) {
        if (auto *w = item->widget()) w->deleteLater();
        delete item;
    }
    const auto &c = quesail::activeThemeSpec().colors;
    if ((!lastResult_.supported && items_.isEmpty()) || lastResult_.cancelled) return;

    int cascadeCount = 0, constraintCount = 0, refCount = 0, scriptCount = 0, containedCount = 0, crossCount = 0;
    for (const auto &it : items_) {
        if (it.crossSchema) ++crossCount;
        if (it.object.kind == QLatin1String("script")) {
            ++scriptCount;
            continue;
        }
        switch (it.role) {
        case DropImpactRole::CascadeDropped: ++cascadeCount; break;
        case DropImpactRole::ConstraintRemoved: ++constraintCount; break;
        case DropImpactRole::ReferenceBroken: ++refCount; break;
        case DropImpactRole::ContainedInSchema: ++containedCount; break;
        }
    }
    if (items_.isEmpty() && !targetStorage_.present && !targetGovernance_.present && lastResult_.error.isEmpty()) {
        pillsLayout_->addWidget(makePill(quesail::trText(QStringLiteral("无外部依赖")), c.bgHover, c.textSecondary, c.borderSubtle, pillsContainer_));
        return;
    }
    if (cascadeCount > 0) {
        const QString lbl = cascade_ ? quesail::trText(QStringLiteral("级联删除 %1")).arg(cascadeCount)
                                     : quesail::trText(QStringLiteral("依赖对象 %1")).arg(cascadeCount);
        pillsLayout_->addWidget(makePill(lbl, c.badgeProdBg, c.badgeProdFg, c.danger, pillsContainer_));
    }
    if (constraintCount > 0) {
        const QString lbl = quesail::trText(QStringLiteral("外键/约束 %1")).arg(constraintCount);
        pillsLayout_->addWidget(makePill(lbl, c.accentSoft, c.accentText, c.accentBorder, pillsContainer_));
    }
    if (refCount > 0) {
        const QString lbl = quesail::trText(QStringLiteral("例程引用 %1")).arg(refCount);
        pillsLayout_->addWidget(makePill(lbl, c.bgHover, c.textSecondary, c.border, pillsContainer_));
    }
    if (scriptCount > 0) {
        const QString lbl = quesail::trText(QStringLiteral("本地脚本")) + QStringLiteral(" ") + QString::number(scriptCount);
        pillsLayout_->addWidget(makePill(lbl, c.accentSoft, c.accentText, c.accentBorder, pillsContainer_));
    }
    if (containedCount > 0) {
        const QString lbl = quesail::trText(QStringLiteral("Schema 内 %1")).arg(containedCount);
        pillsLayout_->addWidget(makePill(lbl, c.accentSoft, c.accentText, c.accentBorder, pillsContainer_));
    }
    if (crossCount > 0) {
        const QString lbl = quesail::trText(QStringLiteral("跨 Schema %1")).arg(crossCount);
        pillsLayout_->addWidget(makePill(lbl, c.badgeProdBg, c.badgeProdFg, c.danger, pillsContainer_));
    }
    if (targetStorage_.present) {
        const QString lbl = quesail::trText(QStringLiteral("总占用")) + QStringLiteral(": ") +
                            quesail::formatUsageBytes(targetStorage_.totalBytes);
        pillsLayout_->addWidget(makePill(lbl, c.bgHover, c.textSecondary, c.border, pillsContainer_));
    }
    if (targetGovernance_.present) {
        quesail::ComplianceRiskLevel risk = quesail::ComplianceRiskLevel::Low;
        if (targetGovernance_.highestRisk == quesail::GovernanceSensitivity::Critical)
            risk = quesail::ComplianceRiskLevel::Critical;
        else if (targetGovernance_.highestRisk == quesail::GovernanceSensitivity::High)
            risk = quesail::ComplianceRiskLevel::High;
        else if (targetGovernance_.highestRisk == quesail::GovernanceSensitivity::Medium)
            risk = quesail::ComplianceRiskLevel::Medium;
        const QString lbl = quesail::trText(QStringLiteral("隐私合规扫描")) + QStringLiteral(": ") +
                            quesail::complianceRiskLevelLabel(risk);
        pillsLayout_->addWidget(makePill(lbl, c.badgeProdBg, c.badgeProdFg, c.danger, pillsContainer_));
    }
}

QString DropImpactPanel::impactLabel(DropImpactRole role) const {
    if (cascade_) {
        switch (role) {
        case DropImpactRole::CascadeDropped: return quesail::trText(QStringLiteral("将被级联删除"));
        case DropImpactRole::ConstraintRemoved: return quesail::trText(QStringLiteral("外键/约束将被移除"));
        case DropImpactRole::ReferenceBroken: return quesail::trText(QStringLiteral("引用可能失效"));
        case DropImpactRole::ContainedInSchema: return quesail::trText(QStringLiteral("Schema 内一并删除"));
        }
    }
    switch (role) {
    case DropImpactRole::CascadeDropped: return quesail::trText(QStringLiteral("依赖此对象（可能阻止删除）"));
    case DropImpactRole::ConstraintRemoved: return quesail::trText(QStringLiteral("存在外键/默认引用"));
    case DropImpactRole::ReferenceBroken: return quesail::trText(QStringLiteral("体内引用此对象"));
    case DropImpactRole::ContainedInSchema: return quesail::trText(QStringLiteral("Schema 内包含对象"));
    }
    return {};
}

QString DropImpactPanel::pathLabel(const DropImpactItem &item) const {
    if (item.depth <= 0) return quesail::trText(QStringLiteral("属于当前 Schema"));
    if (item.depth == 1) return quesail::trText(QStringLiteral("直接依赖"));
    return quesail::trText(QStringLiteral("间接（第 %1 层）· 通过 %2")).arg(item.depth).arg(item.viaLabel);
}

QString DropImpactPanel::objectDisplayName(const DropImpactItem &item) const {
    const auto &o = item.object;
    QString name;
    if (!o.container.isEmpty())
        name = o.schema.isEmpty() ? (o.container + QLatin1Char('.') + o.object)
                                  : (o.schema + QLatin1Char('.') + o.container + QLatin1Char('.') + o.object);
    else
        name = o.schema.isEmpty() ? o.object : (o.schema + QLatin1Char('.') + o.object);
    if (item.crossSchema)
        name += QStringLiteral("  [") + quesail::trText(QStringLiteral("跨 Schema")) + QLatin1Char(']');
    return name;
}

void DropImpactPanel::rebuildTree() {
    tree_->clear();
    if (items_.isEmpty()) return;
    const auto &c = quesail::activeThemeSpec().colors;

    for (const auto &it : items_) {
        auto *row = new QTreeWidgetItem(tree_);
        const QString display = objectDisplayName(it);
        row->setText(0, display);
        row->setIcon(0, quesail::ui::objectIcon(it.object.kind, false));
        row->setToolTip(0, display);
        row->setText(1, it.object.kind == QLatin1String("script")
                            ? quesail::trText(QStringLiteral("本地脚本"))
                            : quesail::trText(quesail::catalogObjectTypeName(it.object.kind)));
        const QString imp = impactLabel(it.role);
        row->setText(2, imp);
        row->setToolTip(2, imp);
        if (it.role == DropImpactRole::CascadeDropped)
            row->setForeground(2, QBrush(QColor(c.danger)));
        else if (it.role == DropImpactRole::ConstraintRemoved || it.role == DropImpactRole::ContainedInSchema)
            row->setForeground(2, QBrush(QColor(c.badgeProdFg)));
        else
            row->setForeground(2, QBrush(QColor(c.textSecondary)));
        const QString path = pathLabel(it);
        row->setText(3, path);
        row->setToolTip(3, path);
    }
    tree_->resizeColumnToContents(0);
    tree_->setColumnWidth(0, qBound(150, tree_->columnWidth(0) + 16, 260));
    tree_->resizeColumnToContents(1);
    tree_->resizeColumnToContents(2);
}

void DropImpactPanel::applyFilter() {
    const QString term = filter_->text().trimmed();
    applyTreeWidgetObjectFilter(
        tree_, term, filterBox_->onlyShowMatches(),
        [&](QTreeWidgetItem *row) {
            for (int col = 0; col < 4; ++col) {
                if (row->text(col).contains(term, Qt::CaseInsensitive))
                    return true;
            }
            return false;
        },
        false);
    tree_->scrollToTop();
}

} // namespace quesail::ui
