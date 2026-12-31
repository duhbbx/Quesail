// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/drop_impact.hpp"
#include "quesail/semantic_graph.hpp"
#include <QFrame>
#include <QVector>

class QHBoxLayout;
class QLabel;
class QProgressBar;
class QTreeWidget;
class QEvent;

namespace quesail::ui {
class Button;
class ObjectFilterBox;
class TextInput;

class DropImpactPanel final : public QFrame {
    Q_OBJECT

public:
    DropImpactPanel(const ConnectionProfile &profile,
                    const QVector<CatalogNode> &targets,
                    bool cascade,
                    bool canConnect = true,
                    QWidget *parent = nullptr);
    ~DropImpactPanel() override;

    void startAnalysis();
    void setTargets(const QVector<CatalogNode> &targets);
    void setCascade(bool cascade);
    bool isCascade() const { return cascade_; }
    void applyResult(const DropImpactResult &result);
    void setSemanticGraph(quesail::SemanticGraph *graph);
    void cancel();
    int itemCount() const { return items_.size(); }
    int blockingDependencyCount() const;

signals:
    void analysisFinished(int totalItems, int blockingItems);

protected:
    void changeEvent(QEvent *event) override;

private:
    void applyTheme();
    void rebuildSummaryPills();
    void rebuildTree();
    void applyFilter();
    const quesail::SemanticGraph *resolveGraph() const;
    quesail::SemanticGraph *resolveMutableGraph() const;
    void ingestRemoteResultIntoGraph(const DropImpactResult &result);
    void mergeSemanticGraphImpact();
    QString impactLabel(DropImpactRole role) const;
    QString pathLabel(const DropImpactItem &item) const;
    QString objectDisplayName(const DropImpactItem &item) const;

    ConnectionProfile profile_;
    QVector<CatalogNode> targets_;
    bool cascade_ = false;
    bool canConnect_ = true;
    Cancellation cancel_;
    bool running_ = false;
    QVector<DropImpactItem> items_;
    DropImpactResult lastResult_;
    quesail::SemanticGraph *semanticGraph_ = nullptr;
    quesail::StorageAspect targetStorage_;
    quesail::GovernanceAspect targetGovernance_;

    QHBoxLayout *pillsLayout_ = nullptr;
    QWidget *pillsContainer_ = nullptr;
    ObjectFilterBox *filterBox_ = nullptr;
    TextInput *filter_ = nullptr;
    Button *refresh_ = nullptr;
    QProgressBar *progress_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QTreeWidget *tree_ = nullptr;
};

} // namespace quesail::ui
