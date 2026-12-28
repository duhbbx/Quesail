// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_pane_partition_bar.hpp"
#include "quesail/i18n.hpp"

#include <QHBoxLayout>
#include <QSignalBlocker>

namespace quesail::ui {

DataPanePartitionBar::DataPanePartitionBar(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("dataPanePartitionBar"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    label_ = new QLabel(quesail::trText(QStringLiteral("分区")), this);
    select_ = new Select(this);
    select_->setObjectName(QStringLiteral("dataPanePartitionSelect"));
    select_->setMinimumWidth(140);
    select_->setSearchMode(Select::SearchMode::Auto);
    connect(select_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!updating_)
            emit partitionSelected(currentPartitionName());
    });

    manageBtn_ = new PushButton(quesail::trText(QStringLiteral("管理分区")), this);
    manageBtn_->setObjectName(QStringLiteral("dataPaneManagePartitionsBtn"));
    manageBtn_->setIcon(quickActionIcon(QuickActionIcon::Settings));
    connect(manageBtn_, &QPushButton::clicked, this, &DataPanePartitionBar::managePartitionsRequested);

    layout->addWidget(label_);
    layout->addWidget(select_);
    layout->addWidget(manageBtn_);
    setVisible(false);
}

void DataPanePartitionBar::updateFromSchema(const quesail::TableDefinition& schema,
                                            const QString& activePartition) {
    spec_ = schema.partitionSpec;
    if (!spec_.enabled && !schema.partitions.isEmpty()) {
        spec_.enabled = true;
        for (const auto& p : schema.partitions) {
            quesail::TablePartitionItem item;
            item.name = item.originalName = p.name;
            item.schema = schema.node.schema;
            item.rawBoundExpr = p.highValue;
            item.ordinalPosition = p.position;
            item.estimatedRows = p.numRows;
            spec_.partitions.append(item);
        }
    }
    const bool hasParts = spec_.enabled || !activePartition.isEmpty();
    setVisible(hasParts);
    if (!hasParts)
        return;

    const QString prev = activePartition.isEmpty() ? currentPartitionName() : activePartition;
    updating_ = true;
    const QSignalBlocker blocker(select_);
    select_->clear();
    select_->addItem(quesail::trText(QStringLiteral("全部分区")), QString{});
    int targetIdx = 0;
    for (int i = 0; i < int(spec_.partitions.size()); ++i) {
        const auto& p = spec_.partitions.at(i);
        select_->addItem(p.name, p.name);
        if (p.name == prev)
            targetIdx = i + 1;
    }
    if (!prev.isEmpty() && targetIdx == 0) {
        select_->addItem(prev, prev);
        targetIdx = select_->count() - 1;
    }
    select_->setCurrentIndex(targetIdx);
    updating_ = false;
}

void DataPanePartitionBar::applyToRequest(quesail::DataPageRequest& req) const {
    const QString pName = currentPartitionName();
    req.partitionName = pName;
    req.partitionSchema.clear();
    req.sqlServerPartitionFunction = spec_.sqlServerFunctionName;
    req.sqlServerPartitionKey = spec_.keyColumns.isEmpty() ? QString{} : spec_.keyColumns.first();
    req.partitionNumber = 0;
    if (pName.isEmpty())
        return;
    for (const auto& p : spec_.partitions) {
        if (p.name == pName) {
            req.partitionSchema = p.schema;
            req.partitionNumber = p.ordinalPosition;
            break;
        }
    }
}

QString DataPanePartitionBar::currentPartitionName() const {
    return select_ ? select_->currentData().toString() : QString{};
}

void DataPanePartitionBar::setBusy(bool busy) {
    if (select_)
        select_->setEnabled(!busy);
    if (manageBtn_)
        manageBtn_->setEnabled(!busy);
}

} // namespace quesail::ui
