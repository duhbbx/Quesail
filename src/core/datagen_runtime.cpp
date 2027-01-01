// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/datagen_runtime.hpp"

#include "data_generation_internal.hpp"
#include "quesail/datagen_hooks.hpp"

namespace quesail {

namespace {

std::shared_ptr<void> createFastLoadSessionGuard(
    Database &db,
    DatabaseKind driver,
    bool enabled,
    const Cancellation &cancel,
    bool inTransaction) {
    return std::make_shared<generation::FastLoadSessionGuard>(
        db, driver, enabled, cancel, inTransaction);
}

} // namespace

void installDatagenRuntimeHooks() {
    registerTableGenerateDataHook(&generation::generateTable);
    registerFastLoadSessionGuardFactory(&createFastLoadSessionGuard);
}

} // namespace quesail
