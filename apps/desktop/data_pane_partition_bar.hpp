// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/data_edit.hpp"

#include <QLabel>
#include <QWidget>

namespace quesail::ui {

class DataPanePartitionBar final : public QWidget {
    Q_OBJECT
  public:
    explicit DataPanePartitionBar(QWidget* parent = nullptr);

    void updateFromSchema(const quesail::TableDefinition& schema,
                          const QString& activePartition = {});
    void applyToRequest(quesail::DataPageRequest& req) const;
    QString currentPartitionName() const;
    void setBusy(bool busy);

  signals:
    void partitionSelected(const QString& partitionName);
    void managePartitionsRequested();

  private:
    QLabel* label_ = nullptr;
    Select* select_ = nullptr;
    PushButton* manageBtn_ = nullptr;
    quesail::TablePartitionSpec spec_;
    bool updating_ = false;
};

} // namespace quesail::ui
