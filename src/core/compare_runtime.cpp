// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/compare_runtime.hpp"

#include "quesail/compare_hooks.hpp"
#include "quesail/data_compare.hpp"
#include "quesail/schema_compare.hpp"

namespace quesail {

void installCompareRuntimeHooks() {
    CompareRuntimeHooks hooks;
    hooks.compareSchemas = &compareSchemas;
    hooks.generateSchemaSyncSql = &generateSchemaSyncSql;
    hooks.compareTableData = &compareTableData;
    hooks.generateDataSyncSql = &generateDataSyncSql;
    registerCompareRuntimeHooks(hooks);
}

} // namespace quesail
