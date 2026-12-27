// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/database_types.hpp"
#include "quesail/nosql_specialized_ops.hpp"

#include <QVector>
#include <functional>

class QLabel;
class QTableWidget;
class QTabWidget;

namespace quesail::ui {
class Button;
class MultiLineInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * Specialized Vector DB Workbench supporting Qdrant, Milvus, Weaviate, and ChromaDB:
 * Top-K similarity search, batch upsert validation/preview, and collection index summary.
 */
class VectorWorkbenchDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    using ExecuteCallback = std::function<void(const QString &command)>;

    explicit VectorWorkbenchDialog(quesail::DatabaseKind initialKind = quesail::DatabaseKind::Qdrant,
                                   const QString &initialCollection = QString(),
                                   ExecuteCallback onExecute = ExecuteCallback(),
                                   QWidget *parent = nullptr);
    ~VectorWorkbenchDialog() override;

    quesail::DatabaseKind currentDatabaseKind() const;
    QTabWidget *tabWidget() const { return tabs_; }
    QTableWidget *hitsTable() const { return hitsTable_; }
    QString searchCommandPreview() const;
    QString upsertCommandPreview() const;
    QString indexSummaryPreview() const;

    void setSearchHits(const QVector<quesail::VectorSearchHit> &hits);
    bool setSearchResponseJson(const QByteArray &json, QString *error = nullptr);
    void regenerateSearchCommand();
    void regenerateUpsertCommand();
    void regenerateIndexSummary();

signals:
    void executeCommandRequested(const QString &command);

protected:
    void changeEvent(QEvent *event) override;

private:
    QWidget *buildSearchTab();
    QWidget *buildBatchUpsertTab();
    QWidget *buildCollectionIndexTab();

    void updateVectorDimensionCounter();
    void updateBatchValidation();
    void showSelectedHitPayload();
    void emitExecute(const QString &command);
    void copyToClipboard(const QString &text);
    void applyTheme();

    ExecuteCallback onExecute_;
    bool applyingTheme_ = false;

    quesail::ui::Select *engineSelect_ = nullptr;
    QTabWidget *tabs_ = nullptr;

    // Tab 1: Top-K Similarity Search
    quesail::ui::TextInput *searchCollectionEdit_ = nullptr;
    quesail::ui::MultiLineInput *queryVectorEdit_ = nullptr;
    QLabel *vectorDimLabel_ = nullptr;
    quesail::ui::TextInput *queryTextEdit_ = nullptr;
    quesail::ui::NumberInput *topKSpin_ = nullptr;
    quesail::ui::Select *metricSelect_ = nullptr;
    quesail::ui::MultiLineInput *filterJsonEdit_ = nullptr;
    quesail::ui::MultiLineInput *searchCmdPreview_ = nullptr;
    QTableWidget *hitsTable_ = nullptr;
    quesail::ui::MultiLineInput *hitPayloadView_ = nullptr;
    QVector<quesail::VectorSearchHit> hits_;

    // Tab 2: Batch Upsert
    quesail::ui::TextInput *upsertCollectionEdit_ = nullptr;
    quesail::ui::MultiLineInput *pointsJsonEdit_ = nullptr;
    QLabel *batchStatusLabel_ = nullptr;
    quesail::ui::MultiLineInput *upsertCmdPreview_ = nullptr;

    // Tab 3: Collection Index Summary
    quesail::ui::TextInput *idxCollectionEdit_ = nullptr;
    quesail::ui::NumberInput *idxDimsSpin_ = nullptr;
    quesail::ui::Select *idxMetricSelect_ = nullptr;
    quesail::ui::NumberInput *idxMSpin_ = nullptr;
    quesail::ui::NumberInput *idxEfSpin_ = nullptr;
    quesail::ui::MultiLineInput *idxSummaryView_ = nullptr;
};
