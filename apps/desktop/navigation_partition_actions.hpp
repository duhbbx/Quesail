// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/partition_spec.hpp"

#include <QMenu>
#include <QString>
#include <functional>

class MainWindow;
class QTreeWidgetItem;

namespace quesail::ui {

void openPartitionOpsDialog(QWidget* parent,
                            const quesail::ConnectionProfile& profile,
                            const quesail::CatalogNode& node,
                            quesail::PartitionOpKind initialOp,
                            const QString& initialPartition,
                            std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile,
                            std::function<void()> onChanged = {});

void appendPartitionContextActions(QMenu& menu,
                                   QWidget* parent,
                                   const quesail::ConnectionProfile& profile,
                                   const quesail::CatalogNode& node,
                                   bool readOnly,
                                   bool idle,
                                   std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile,
                                   std::function<void()> onChanged = {},
                                   std::function<void(const quesail::CatalogNode&, quesail::PartitionOpKind, const QString&)> openPane = {},
                                   std::function<void(const QString&, const QString&, const QString&)> openQuery = {});

bool isPartitionCatalogObjectKind(const QString& kind);

quesail::CatalogNode buildPartitionPreviewTableNode(quesail::DatabaseKind driver,
                                                    const quesail::CatalogNode& partitionNode);

} // namespace quesail::ui
