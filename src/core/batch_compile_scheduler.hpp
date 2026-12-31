// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/source_design.hpp"

#include <QVector>
#include <functional>

namespace quesail {

// Queries catalog dependency edges among the given nodes on an existing session.
// Silently returns an empty vector on unsupported drivers or permission/catalog errors.
QVector<BatchCompileDependencyEdge> loadBatchCompileDependencies(
    Database &db,
    const ConnectionProfile &profile,
    const QVector<CatalogNode> &nodes,
    const Cancellation &cancel = cancellation());

// Executes dependency-aware, session-reusing batch compilation with fixed-point
// multi-pass retry and cycle (SCC) diagnostics.
BatchCompileObjectsResult compileCatalogObjectsScheduled(
    const ConnectionProfile &profile,
    const QVector<CatalogNode> &nodes,
    const Cancellation &cancel,
    const std::function<void(int done, int total, const BatchCompileItemResult &)> &onProgress,
    bool retryFailedPass);

} // namespace quesail
