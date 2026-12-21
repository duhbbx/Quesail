// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_management.hpp"

namespace quesail {
bool objectTableMetadataSupported(DatabaseKind kind);
bool isBatchableTableChildKind(const QString& kind);
bool supportsTableChildDdl(DatabaseKind driver, const QString& kind, CatalogDdl action);
bool supportsTableChildBatchDrop(DatabaseKind driver, const QString& kind);
QString terminateTableChildSql(QString sql, DatabaseKind driver);
QString readTableChildDdl(Database& db, const ConnectionProfile& original, const CatalogNode& node,
                          CatalogDdl action, const Cancellation& cancel);
QStringList tableChildBatchDropPreviewSql(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes);
CatalogBatchDropResult dropTableChildBatch(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                                           const TaskContext& context);
} // namespace quesail
