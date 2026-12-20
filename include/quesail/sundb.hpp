// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/source_design.hpp"
#include "quesail/table_design.hpp"

namespace quesail {
QString sunDbCurrentSchema(Database&, const Cancellation&);
QString sunDbTableIdentity(Database&, const CatalogNode&, const Cancellation&);
SourceDefinition readSunDbView(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
}
