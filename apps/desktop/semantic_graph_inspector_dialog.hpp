// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"

class QEvent;
class QFrame;
class QLabel;
class QTreeWidget;

namespace quesail {
class SemanticGraph;
struct EntityId;
}

namespace quesail::ui {

class SemanticGraphWorkspaceIndexer;

/**
 * Read-only desktop diagnostic inspector for the shared Unified Semantic Graph.
 * Zero database queries: inspects live Layer 1-4 stats, nodes, storage/PII
 * aspects, view column lineage, and transitive downstream impact.
 */
class SemanticGraphInspectorDialog final : public Dialog {
    Q_OBJECT

public:
    SemanticGraphInspectorDialog(const quesail::SemanticGraph *graph,
                                 SemanticGraphWorkspaceIndexer *indexer = nullptr,
                                 QWidget *parent = nullptr);

    void refreshStats();
    void searchNodes(const QString &query);
    int matchedNodeCount() const;
    int detailRowCount() const;
    QString statsSummaryText() const;

protected:
    void changeEvent(QEvent *event) override;

private:
    void applyTheme();
    void populateNodeDetails(const quesail::EntityId &id);
    static QString entityKindLabel(int kindValue);

    const quesail::SemanticGraph *graph_ = nullptr;
    SemanticGraphWorkspaceIndexer *indexer_ = nullptr;
    QFrame *statsStrip_ = nullptr;
    QLabel *statsLabel_ = nullptr;
    TextInput *searchInput_ = nullptr;
    QTreeWidget *nodesTree_ = nullptr;
    QTreeWidget *detailsTree_ = nullptr;
};

} // namespace quesail::ui
