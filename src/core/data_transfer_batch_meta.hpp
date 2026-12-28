// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/table_design.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// Reads full table metadata for data-transfer planning using er::reverse()
// batch queries when supported, falling back per table if any entry is missing.
QVector<TableDefinition> readTransferSourceTables(
    Database &srcDb,
    const ConnectionProfile &scopedSrc,
    const QString &sourceSchema,
    const QVector<CatalogNode> &targets,
    const Cancellation &cancel,
    QStringList &warnings);

} // namespace quesail
