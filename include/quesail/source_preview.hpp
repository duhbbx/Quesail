// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "source_design.hpp"

namespace quesail {
// May return a read-only trigger body. Never use this for migration, export
// or change detection, which require the complete definition.
SourceDefinition readSourceForEditor(Database &, const ConnectionProfile &, const CatalogNode &,
                                     const Cancellation &);
} // namespace quesail
