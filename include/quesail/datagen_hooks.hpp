// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/table_actions.hpp"
#include <memory>

namespace quesail {

using TableGenerateDataHook = void (*)(
    Database &,
    const ConnectionProfile &,
    const TableTask &,
    const Cancellation &,
    TableTaskResult &,
    const GenerationProgress &,
    const std::function<QString(const QVariant &, DatabaseKind)> &,
    const std::function<void()> &,
    const std::function<void()> &,
    bool);

using FastLoadSessionGuardFactory = std::shared_ptr<void> (*)(
    Database &,
    DatabaseKind,
    bool,
    const Cancellation &,
    bool);

void registerTableGenerateDataHook(TableGenerateDataHook hook);
TableGenerateDataHook tableGenerateDataHook();

void registerFastLoadSessionGuardFactory(FastLoadSessionGuardFactory factory);
FastLoadSessionGuardFactory fastLoadSessionGuardFactory();
std::shared_ptr<void> makeFastLoadSessionGuard(
    Database &db,
    DatabaseKind driver,
    bool enabled,
    const Cancellation &cancel,
    bool inTransaction);

void invokeTableGenerateData(
    Database &db,
    const ConnectionProfile &profile,
    const TableTask &task,
    const Cancellation &cancel,
    TableTaskResult &out,
    const GenerationProgress &progress,
    const std::function<QString(const QVariant &, DatabaseKind)> &literal,
    const std::function<void()> &beginWrite = {},
    const std::function<void()> &commitAndReopenTx = {},
    bool inTransaction = false);

} // namespace quesail
