// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/data_edit.hpp"

#include <QLabel>
#include <QSet>
#include <QWidget>

namespace quesail::ui {

void applyNodePartitionPropsToRequest(const quesail::CatalogNode& node,
                                      quesail::DataPageRequest& req);

QString buildPartitionAwarePreviewSql(quesail::DatabaseKind driver,
                                      const quesail::CatalogNode& tableNode,
                                      const quesail::DataPageRequest& req,
                                      const QString& baseSelectSql);

QString formatPartitionTabTitleSuffix(const quesail::DataPageRequest& req);

class DataPanePartitionBar final : public QWidget {
    Q_OBJECT
  public:
    explicit DataPanePartitionBar(QWidget* parent = nullptr);

    void setDatabaseKind(quesail::DatabaseKind driver);
    void updateFromSchema(const quesail::TableDefinition& schema,
                          const QString& activePartition = {},
                          const QStringList& activePartitions = {});
    void applyToRequest(quesail::DataPageRequest& req) const;
    QString currentPartitionName() const;
    QStringList currentPartitionNames() const;
    void setBusy(bool busy);

  signals:
    void partitionSelected(const QString& partitionName);
    void managePartitionsRequested();

  private:
    void rebuildMultiMenu();
    void updateMultiButtonText();

    quesail::DatabaseKind driver_ = quesail::DatabaseKind::Unknown;
    QLabel* label_ = nullptr;
    Select* select_ = nullptr;
    PushButton* multiBtn_ = nullptr;
    PushButton* manageBtn_ = nullptr;
    quesail::TablePartitionSpec spec_;
    QStringList selectedMulti_;
    bool activeIsSub_ = false;
    bool updating_ = false;
};

} // namespace quesail::ui
