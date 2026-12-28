// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/partition_spec.hpp"

#include <QDateEdit>
#include <QLabel>
#include <QStandardItemModel>
#include <QTableView>
#include <functional>

class SqlReadOnlyView;

namespace quesail::ui {

class PartitionOpsDialog final : public Dialog {
    Q_OBJECT
  public:
    using ProfileResolver = std::function<std::optional<quesail::ConnectionProfile>()>;

    PartitionOpsDialog(const quesail::ConnectionProfile& profile,
                       const quesail::CatalogNode& targetNode,
                       quesail::PartitionOpKind initialOp = quesail::PartitionOpKind::Add,
                       const QString& initialPartition = {},
                       ProfileResolver resolveProfile = {},
                       QWidget* parent = nullptr);
    ~PartitionOpsDialog() override;

    void setPartitionSpecForTest(const quesail::TablePartitionSpec& spec);
    QString sqlPreviewText() const;
    void selectOperation(quesail::PartitionOpKind op);
    void setBoundInputsForTest(const QString& partName, const QString& lower, const QString& upper);
    void setBatchTimeInputsForTest(const QString& prefix, quesail::TimePartitionGranularity gran,
                                   const QDate& start, int count, bool includeCatchAll);
    bool isUpdateGlobalIndexesChecked() const;

  signals:
    void partitionsChanged(const QString& profileId, const quesail::CatalogNode& tableNode);

  protected:
    void changeEvent(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

  private:
    void buildUi();
    void applyThemePalette();
    void populateOperations();
    void populatePartitionTable();
    void updateFormVisibility();
    void refreshSqlPreview();
    void loadPartitionsAsync();
    void executeCurrentSql();
    quesail::PartitionOpKind currentOp() const;
    QStringList buildCurrentSqlStatements(QString* errorOut) const;
    void setFeedback(const QString& text, bool isError = false, bool isWarning = false);

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode tableNode_;
    quesail::PartitionCapabilities caps_;
    quesail::TablePartitionSpec spec_;
    quesail::PartitionOpKind initialOp_ = quesail::PartitionOpKind::Add;
    QString initialPartition_;
    ProfileResolver resolveProfile_;
    std::shared_ptr<std::atomic_bool> cancel_;
    bool busy_ = false;
    bool closing_ = false;

    QLabel* titleLabel_ = nullptr;
    QLabel* strategyBadge_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QLabel* warningLabel_ = nullptr;
    QLabel* feedbackLabel_ = nullptr;
    QLabel* boundHintLabel_ = nullptr;
    QLabel* updateGlobalNote_ = nullptr;

    PushButton* refreshBtn_ = nullptr;
    PushButton* executeBtn_ = nullptr;
    PushButton* closeBtn_ = nullptr;

    QTableView* tableView_ = nullptr;
    QStandardItemModel* tableModel_ = nullptr;

    Select* opSelect_ = nullptr;
    Select* boundKindSelect_ = nullptr;
    TextInput* partNameInput_ = nullptr;
    TextInput* secondPartInput_ = nullptr;
    TextInput* lowerBoundInput_ = nullptr;
    TextInput* upperBoundInput_ = nullptr;
    TextInput* listValuesInput_ = nullptr;
    TextInput* targetTableInput_ = nullptr;
    TextInput* tablespaceInput_ = nullptr;
    TextInput* commentInput_ = nullptr;
    TextInput* rawClauseInput_ = nullptr;
    NumberInput* hashCountInput_ = nullptr;
    NumberInput* modulusInput_ = nullptr;
    NumberInput* remainderInput_ = nullptr;

    QWidget* batchWidget_ = nullptr;
    TextInput* batchPrefixInput_ = nullptr;
    Select* batchGranularitySelect_ = nullptr;
    Select* batchDateFormatSelect_ = nullptr;
    QDateEdit* batchStartDateEdit_ = nullptr;
    NumberInput* batchCountInput_ = nullptr;
    CheckBox* batchCatchAllCheck_ = nullptr;

    QWidget* singleFormWidget_ = nullptr;
    QWidget* partNameRow_ = nullptr;
    QWidget* secondPartRow_ = nullptr;
    QWidget* boundKindRow_ = nullptr;
    QWidget* lowerRow_ = nullptr;
    QWidget* upperRow_ = nullptr;
    QWidget* listRow_ = nullptr;
    QWidget* hashRow_ = nullptr;
    QWidget* modulusRow_ = nullptr;
    QWidget* targetTableRow_ = nullptr;
    QWidget* tablespaceRow_ = nullptr;
    QWidget* commentRow_ = nullptr;
    QWidget* rawClauseRow_ = nullptr;

    CheckBox* updateGlobalCheck_ = nullptr;
    CheckBox* detachConcurrentCheck_ = nullptr;
    CheckBox* withoutValidationCheck_ = nullptr;

    ::SqlReadOnlyView* sqlPreview_ = nullptr;
};

} // namespace quesail::ui
