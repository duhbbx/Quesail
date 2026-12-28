// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/partition_spec.hpp"
#include "quesail/table_partition_ddl.hpp"

#include <QLabel>
#include <QStandardItemModel>
#include <QTableView>
#include <QWidget>

namespace quesail::ui {

class TablePartitionEditor final : public QWidget {
    Q_OBJECT
  public:
    explicit TablePartitionEditor(const quesail::ConnectionProfile& profile,
                                  QWidget* parent = nullptr);

    void loadSpec(const quesail::TablePartitionSpec& spec, bool tableExists, bool readOnly,
                  const QVector<quesail::TablePartitionInfo>& legacyPartitions = {});
    void setTableContext(const quesail::CatalogNode& tableNode,
                         const QVector<quesail::TableColumn>& columns,
                         const QVector<quesail::TableObject>& objects);
    quesail::TablePartitionSpec spec() const;
    int partitionCount() const;
    void revalidate();

    void setEnabledForTest(bool enabled);
    void setStrategyForTest(quesail::PartitionStrategy strategy);
    void setKeyExpressionForTest(const QString& expr);
    void addPartitionRowForTest(const quesail::TablePartitionItem& item);
    void applyBatchTimeForTest(const quesail::TimePartitionBatchSpec& batch);
    QString validationSummaryText() const;
    bool hasFixPrimaryKeyButton() const;
    void triggerFixPrimaryKeyForTest();

  signals:
    void specChanged();
    void addColumnsToPrimaryKeyRequested(const QStringList& columns);
    void managePartitionsRequested();

  protected:
    void changeEvent(QEvent* event) override;

  private:
    void buildUi();
    void applyThemePalette();
    void updateControlStates();
    void populateTableFromSpec();
    void syncTableToItems();
    void showColumnPicker();
    void showBatchTimeDialog();
    void addDefaultRow();
    void addCatchAllRow();
    void moveSelectedRow(int delta);
    void removeSelectedRow();
    quesail::PartitionStrategy currentStrategy() const;
    quesail::PartitionBoundKind defaultBoundKindForCurrentStrategy() const;

    quesail::ConnectionProfile profile_;
    quesail::PartitionCapabilities caps_;
    quesail::CatalogNode tableNode_;
    QVector<quesail::TableColumn> columns_;
    QVector<quesail::TableObject> objects_;
    quesail::TablePartitionSpec spec_;
    bool tableExists_ = false;
    bool readOnly_ = false;
    bool loading_ = false;
    QStringList missingPkCols_;

    CheckBox* enabledCheck_ = nullptr;
    QWidget* bodyWidget_ = nullptr;
    Select* strategySelect_ = nullptr;
    TextInput* keyExprInput_ = nullptr;
    PushButton* pickColsBtn_ = nullptr;
    QWidget* hashCountWrap_ = nullptr;
    NumberInput* hashCountInput_ = nullptr;
    QWidget* intervalWrap_ = nullptr;
    TextInput* intervalInput_ = nullptr;

    QWidget* sqlServerWrap_ = nullptr;
    TextInput* ssFunctionInput_ = nullptr;
    TextInput* ssSchemeInput_ = nullptr;
    Select* ssRangeSideSelect_ = nullptr;
    TextInput* ssBoundaryTypeInput_ = nullptr;
    TextInput* ssFilegroupsInput_ = nullptr;

    PushButton* subToggleBtn_ = nullptr;
    QWidget* subWrap_ = nullptr;
    Select* subStrategySelect_ = nullptr;
    TextInput* subKeyInput_ = nullptr;
    NumberInput* subCountInput_ = nullptr;

    QLabel* lockHintLabel_ = nullptr;
    PushButton* addRowBtn_ = nullptr;
    PushButton* batchTimeBtn_ = nullptr;
    PushButton* addCatchAllBtn_ = nullptr;
    PushButton* moveUpBtn_ = nullptr;
    PushButton* moveDownBtn_ = nullptr;
    PushButton* removeRowBtn_ = nullptr;
    PushButton* manageOpsBtn_ = nullptr;

    QTableView* tableView_ = nullptr;
    QStandardItemModel* tableModel_ = nullptr;

    QWidget* validationBar_ = nullptr;
    QLabel* validationLabel_ = nullptr;
    PushButton* fixPkBtn_ = nullptr;
};

} // namespace quesail::ui
