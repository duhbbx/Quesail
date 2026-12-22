// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_management.hpp"

namespace quesail {

bool populatePgExtendedObjectDetails(Database &db, const ConnectionProfile &profile,
                                     const CatalogNode &node, const Cancellation &cancel,
                                     CatalogObjectDetails &details);

} // namespace quesail
