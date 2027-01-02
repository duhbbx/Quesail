// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/catalog.hpp"
#include "quesail/partition_spec.hpp"
#include "workspace_pane.hpp"

#include <QDateEdit>
#include <QLabel>
#include <QSet>
#include <QStandardItemModel>
#include <QTableView>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QFrame;
class SqlReadOnlyView;

namespace quesail::ui {

class PartitionOpsPane final : public WorkspacePane {
    Q_OBJECT

  public:
    using ProfileResolver = std::function<std::optional<quesail::ConnectionProfile>()>;

    PartitionOpsPane(const quesail::ConnectionProfile& profile,
                     const quesail::CatalogNode& targetNode,
                     quesail::PartitionOpKind initialOp,
                     const QString& initialPartition,
                     ProfileResolver resolveProfile,
                     QWidget* parent = nullptr);
    ~PartitionOpsPane() override;

    QJsonObject sessionState() const override { return {}; }
    void setBusy(bool busy) override;

    bool matchesTable(const QString& pid, const quesail::CatalogNode& node) const;
    QString tabTitle() const;
    void selectOperation(quesail::PartitionOpKind op, const QString& partitionName = {});
    void loadPartitionsAsync();

    // Test & programmatic inspection helpers.
    void applyPartitionSpecForTest(const quesail::TablePartitionSpec& spec);
    void setPartitionChecked(int row, bool checked);
    QStringList checkedPartitionNames() const;
    QString currentSqlPreview() const;
    int partitionRowCount() const;
    QString skewSummaryText() const;
    void triggerViewSelectedData();
    void triggerNewSelectedQuery();

  signals:
    void partitionsChanged(const QString& profileId, const quesail::CatalogNode& tableNode);
    void openPartitionDataRequested(const QString& profileId, const quesail::CatalogNode& partitionTableNode);
    void openPartitionQueryRequested(const QString& profileId, const QString& database, const QString& schema, const QString& sql);

  private:
    void buildUi();
    void applyThemeColors();
    void populateOperations();
    void populateTable(const quesail::TablePartitionSpec& spec);
    void updateSummaryCards();
    void updateFormVisibility();
    void updateMultiSelectionButtons();
    void filterPartitionRows(const QString& term);
    QStringList buildCurrentSqlStatements(QString* errorOut = nullptr) const;
    void refreshSqlPreview();
    void executeCurrentOperation();
    quesail::PartitionOpKind currentOp() const;
    QString selectedPartitionName() const;
    quesail::CatalogNode buildSelectedPartitionNode(const QString& partName) const;
    bool findMaxValueCatchAll(quesail::TablePartitionItem* out) const;
    void setFeedback(const QString& text, bool isError = false);

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode tableNode_;
    quesail::PartitionCapabilities caps_;
    quesail::TablePartitionSpec spec_;
    quesail::PartitionOpKind initialOp_ = quesail::PartitionOpKind::Add;
    QString initialPartition_;
    ProfileResolver resolveProfile_;
    std::shared_ptr<std::atomic_bool> cancel_;
    bool opBusy_ = false;
    bool closing_ = false;
    bool updatingModel_ = false;

    QFrame* headerCard_ = nullptr;
    QLabel* titleLabel_ = nullptr;
    QLabel* strategyBadge_ = nullptr;
    QFrame* prodBanner_ = nullptr;
    QLabel* prodLabel_ = nullptr;

    QFrame* cardTotal_ = nullptr;
    QFrame* cardRows_ = nullptr;
    QFrame* cardSize_ = nullptr;
    QFrame* cardSkew_ = nullptr;
    QLabel* valTotal_ = nullptr;
    QLabel* valRows_ = nullptr;
    QLabel* valSize_ = nullptr;
    QLabel* valSkew_ = nullptr;

    Button* refreshBtn_ = nullptr;
    Button* openTableBtn_ = nullptr;
    TextInput* filterInput_ = nullptr;
    Button* viewDataBtn_ = nullptr;
    Button* newQueryBtn_ = nullptr;
    Button* mergeCheckedBtn_ = nullptr;
    Button* truncateCheckedBtn_ = nullptr;
    Button* dropCheckedBtn_ = nullptr;

    QStandardItemModel* tableModel_ = nullptr;
    QTableView* tableView_ = nullptr;

    Select* opSelect_ = nullptr;
    QLabel* smartHintLabel_ = nullptr;
    QLabel* warningLabel_ = nullptr;

    QWidget* singleForm_ = nullptr;
    QWidget* partNameRow_ = nullptr;
    QWidget* secondPartRow_ = nullptr;
    QWidget* boundKindRow_ = nullptr;
    QWidget* lowerRow_ = nullptr;
    QWidget* upperRow_ = nullptr;
    QWidget* listRow_ = nullptr;
    QWidget* hashRow_ = nullptr;
    QWidget* modulusRow_ = nullptr;
    QWidget* targetNameRow_ = nullptr;
    QWidget* storageRow_ = nullptr;
    QWidget* commentRow_ = nullptr;
    QWidget* rawClauseRow_ = nullptr;

    TextInput* partNameInput_ = nullptr;
    TextInput* secondPartInput_ = nullptr;
    Select* boundKindSelect_ = nullptr;
    TextInput* lowerBoundInput_ = nullptr;
    TextInput* upperBoundInput_ = nullptr;
    TextInput* listValuesInput_ = nullptr;
    NumberInput* hashCountInput_ = nullptr;
    NumberInput* modulusInput_ = nullptr;
    NumberInput* remainderInput_ = nullptr;
    TextInput* targetNameInput_ = nullptr;
    TextInput* storageInput_ = nullptr;
    TextInput* commentInput_ = nullptr;
    TextInput* rawClauseInput_ = nullptr;

    QWidget* batchWidget_ = nullptr;
    TextInput* batchPrefixInput_ = nullptr;
    Select* batchGranularitySelect_ = nullptr;
    Select* batchDateFormatSelect_ = nullptr;
    QDateEdit* batchStartDateEdit_ = nullptr;
    NumberInput* batchCountInput_ = nullptr;
    CheckBox* batchCatchAllCheck_ = nullptr;

    CheckBox* updateGlobalCheck_ = nullptr;
    CheckBox* detachConcurrentCheck_ = nullptr;
    CheckBox* withoutValidationCheck_ = nullptr;

    ::SqlReadOnlyView* sqlPreview_ = nullptr;
    QLabel* feedbackLabel_ = nullptr;
    Button* openSqlBtn_ = nullptr;
    Button* execBtn_ = nullptr;
};

} // namespace quesail::ui
