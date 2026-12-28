// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_management.hpp"

#include <QString>
#include <QVector>
#include <optional>

namespace quesail {

// Best-effort batched metadata prefetch for writeCatalogBatchSql().
// Returns a vector of size nodes.size(); empty entries fall back transparently
// to the standard per-object path. Always rethrows on cancellation.
QVector<QString> tryPrefetchCatalogBatchSql(
    Database& db,
    const ConnectionProfile& profile,
    const QVector<CatalogNode>& nodes,
    std::optional<StatementTemplate> statement,
    const TaskContext& task);

} // namespace quesail
