// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/table_design.hpp"

namespace quesail::design {

// Best-effort read-only enrichment of TableColumn metadata (DOMAIN base type & CHECK,
// ENUM labels, COMPOSITE fields, SQL Server UDT alias base types, DuckDB named ENUMs).
// Never throws on restricted accounts or older server catalogs.
void enrichTableColumnTypeMetadata(Database &db, const ConnectionProfile &profile,
                                   TableDefinition &table, const Cancellation &cancel);

} // namespace quesail::design
