// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

namespace quesail {

/**
 * Idempotently registers quesail_migration runtime handlers (worker migration
 * RPC dispatch + cross-dialect data transfer hooks) into quesail_core.
 */
void installMigrationRuntimeHooks();

} // namespace quesail
