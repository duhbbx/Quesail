// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_management.hpp"

#include <QString>
#include <QVector>
#include <optional>

namespace quesail {

// Extended batch metadata prefetch for SQL Server, ClickHouse, DuckDB, and
// non-table objects (view/sequence/function/procedure/trigger/package) across
// DM8, Oracle/OB-Oracle, PostgreSQL native family, and MySQL family.
void tryPrefetchCatalogBatchSqlExt(
    Database& db,
    const ConnectionProfile& profile,
    const QVector<CatalogNode>& nodes,
    const QString& kind,
    std::optional<StatementTemplate> statement,
    const TaskContext& task,
    QVector<QString>& results);

} // namespace quesail
