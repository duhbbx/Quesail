// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/source_design.hpp"

#include <QVector>
#include <functional>

namespace quesail {

// Executes a pass of native Oracle / Dameng / YashanDB object compilations on
// a single shared Database session, then verifies object statuses and compile
// diagnostics in batched IN (...) queries (at most 2 queries per 64-name chunk)
// instead of issuing 2-3 round trips per compiled object.
void compileNativeOracleBatchPass(
    Database &db,
    const ConnectionProfile &profile,
    QVector<BatchCompileItemResult> &items,
    const QVector<int> &indices,
    const Cancellation &cancel,
    const std::function<void(int done, int total, const BatchCompileItemResult &)> &onProgress,
    int totalCount,
    bool isRetryPass,
    bool &cancelled);

} // namespace quesail
